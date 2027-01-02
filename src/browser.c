#include "browser.h"
#include "llm.h"
#include "workspace.h"
#include <curl/curl.h>
#include <errno.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <bcrypt.h>
#include <process.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET br_sock_t;
#define BR_INVALID_SOCK INVALID_SOCKET
#define br_close_sock(s) closesocket(s)
#define br_pid() ((int)_getpid())
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
typedef int br_sock_t;
#define BR_INVALID_SOCK (-1)
#define br_close_sock(s) close(s)
#define br_pid() ((int)getpid())
#endif

#define BR_MAX_WS_PAYLOAD (32u * 1024u * 1024u)
#define BR_MAX_LOG_ENTRIES 100

struct BrowserSession {
    char *exe_path;
    char *profile_dir;
    char *ws_url;
    char *current_url;
    char *main_frame_id;
    int width;
    int height;
    bool mobile;
    int next_id;
    int shot_seq;
    bool load_fired;
    bool page_loading;
    bool ws_open;
    gint64 last_net_activity_us;
    br_sock_t sock;
    GByteArray *ws_rx;
    GByteArray *ws_frag;
    bool ws_in_frag;
    GHashTable *inflight_reqs; // char* requestId -> gint64* started_us
    GPtrArray *console_logs;   // char*
    GPtrArray *network_errors; // char*
    guint64 console_seq;       // monotonic count of pushed console_logs entries
#ifdef _WIN32
    HANDLE proc;
    HANDLE job;
    HANDLE stderr_r;
#else
    pid_t pid;
    int stderr_r;
#endif
};

static volatile gint g_browser_seq = 0;
static GMutex g_live_browsers_lock;
static GPtrArray *g_live_browsers = NULL;

static void ring_push(GPtrArray *arr, char *line) {
    if (!arr || !line) {
        g_free(line);
        return;
    }
    while (arr->len >= BR_MAX_LOG_ENTRIES) {
        g_ptr_array_remove_index(arr, 0);
    }
    g_ptr_array_add(arr, line);
}

static void br_push_console_log(BrowserSession *bs, char *line) {
    if (!bs || !line) {
        g_free(line);
        return;
    }
    ring_push(bs->console_logs, line);
    bs->console_seq++;
}

bool browser_urls_same_document(const char *a, const char *b) {
    if (!a || !*a || !b || !*b) {
        return false;
    }
    const char *ha = strchr(a, '#');
    const char *hb = strchr(b, '#');
    size_t la = ha ? (size_t)(ha - a) : strlen(a);
    size_t lb = hb ? (size_t)(hb - b) : strlen(b);
    return la == lb && memcmp(a, b, la) == 0;
}

static void br_clear_page_logs(BrowserSession *bs) {
    if (!bs) {
        return;
    }
    if (bs->console_logs) {
        g_ptr_array_set_size(bs->console_logs, 0);
    }
    if (bs->network_errors) {
        g_ptr_array_set_size(bs->network_errors, 0);
    }
}

static bool br_cancelled(const ToolContext *tc) {
    return tc && tc->cancel_flag && g_atomic_int_get(tc->cancel_flag) != 0;
}

static void br_rm_tree(const char *path) {
    if (!path || !*path ||
        (!g_file_test(path, G_FILE_TEST_EXISTS) && !g_file_test(path, G_FILE_TEST_IS_SYMLINK))) {
        return;
    }
    if (g_file_test(path, G_FILE_TEST_IS_DIR) && !g_file_test(path, G_FILE_TEST_IS_SYMLINK)) {
        GDir *d = g_dir_open(path, 0, NULL);
        if (d) {
            const char *name;
            while ((name = g_dir_read_name(d)) != NULL) {
                g_autofree char *child = g_build_filename(path, name, NULL);
                br_rm_tree(child);
            }
            g_dir_close(d);
        }
        g_rmdir(path);
    } else {
        g_unlink(path);
    }
}

static void br_ws_close(BrowserSession *bs) {
    if (!bs) {
        return;
    }
    if (bs->sock != BR_INVALID_SOCK) {
        br_close_sock(bs->sock);
        bs->sock = BR_INVALID_SOCK;
    }
    bs->ws_open = false;
    bs->page_loading = false;
    bs->load_fired = false;
    bs->last_net_activity_us = 0;
    g_clear_pointer(&bs->main_frame_id, g_free);
    if (bs->inflight_reqs) {
        g_hash_table_remove_all(bs->inflight_reqs);
    }
    if (bs->ws_rx) {
        g_byte_array_set_size(bs->ws_rx, 0);
    }
    if (bs->ws_frag) {
        g_byte_array_set_size(bs->ws_frag, 0);
    }
    bs->ws_in_frag = false;
}

static void br_kill_process_only(BrowserSession *bs) {
    if (!bs) {
        return;
    }
    br_ws_close(bs);
#ifdef _WIN32
    if (bs->stderr_r) {
        CloseHandle(bs->stderr_r);
        bs->stderr_r = NULL;
    }
    if (bs->job) {
        TerminateJobObject(bs->job, 0);
        CloseHandle(bs->job);
        bs->job = NULL;
    }
    if (bs->proc) {
        if (WaitForSingleObject(bs->proc, 500) == WAIT_TIMEOUT) {
            TerminateProcess(bs->proc, 0);
            WaitForSingleObject(bs->proc, 500);
        }
        CloseHandle(bs->proc);
        bs->proc = NULL;
    }
#else
    if (bs->stderr_r >= 0) {
        close(bs->stderr_r);
        bs->stderr_r = -1;
    }
    if (bs->pid > 0) {
        kill(-bs->pid, SIGTERM);
        int st = 0;
        for (int i = 0; i < 12; i++) {
            if (waitpid(bs->pid, &st, WNOHANG) != 0) {
                bs->pid = -1;
                break;
            }
            g_usleep(25000);
        }
        if (bs->pid > 0) {
            kill(-bs->pid, SIGKILL);
            while (waitpid(bs->pid, &st, 0) < 0 && errno == EINTR) {
            }
            bs->pid = -1;
        }
    }
#endif
    if (bs->profile_dir && *bs->profile_dir) {
        br_rm_tree(bs->profile_dir);
        g_clear_pointer(&bs->profile_dir, g_free);
    }
}

static void br_cleanup_all_at_exit(void) {
    g_mutex_lock(&g_live_browsers_lock);
    if (g_live_browsers) {
        for (guint i = 0; i < g_live_browsers->len; i++) {
            br_kill_process_only(g_live_browsers->pdata[i]);
        }
        g_ptr_array_set_size(g_live_browsers, 0);
    }
    g_mutex_unlock(&g_live_browsers_lock);
}

static void br_registry_init(void) {
    static gsize once = 0;
    if (g_once_init_enter(&once)) {
        g_live_browsers = g_ptr_array_new();
        atexit(br_cleanup_all_at_exit);
        g_once_init_leave(&once, 1);
    }
}

void browser_session_free(BrowserSession *bs) {
    if (!bs) {
        return;
    }
    g_mutex_lock(&g_live_browsers_lock);
    if (g_live_browsers) {
        g_ptr_array_remove_fast(g_live_browsers, bs);
    }
    g_mutex_unlock(&g_live_browsers_lock);
    br_kill_process_only(bs);
    g_free(bs->exe_path);
    g_free(bs->profile_dir);
    g_free(bs->ws_url);
    g_free(bs->current_url);
    g_free(bs->main_frame_id);
    if (bs->inflight_reqs) {
        g_hash_table_unref(bs->inflight_reqs);
    }
    if (bs->ws_rx) {
        g_byte_array_free(bs->ws_rx, TRUE);
    }
    if (bs->ws_frag) {
        g_byte_array_free(bs->ws_frag, TRUE);
    }
    if (bs->console_logs) {
        g_ptr_array_unref(bs->console_logs);
    }
    if (bs->network_errors) {
        g_ptr_array_unref(bs->network_errors);
    }
    g_free(bs);
}

static BrowserSession *browser_session_new(void) {
    br_registry_init();
    BrowserSession *bs = g_new0(BrowserSession, 1);
    bs->sock = BR_INVALID_SOCK;
    bs->width = 1280;
    bs->height = 800;
    bs->next_id = 1;
    bs->ws_rx = g_byte_array_new();
    bs->ws_frag = g_byte_array_new();
    bs->inflight_reqs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    bs->console_logs = g_ptr_array_new_with_free_func(g_free);
    bs->network_errors = g_ptr_array_new_with_free_func(g_free);
#ifndef _WIN32
    bs->pid = -1;
    bs->stderr_r = -1;
#endif
    g_mutex_lock(&g_live_browsers_lock);
    g_ptr_array_add(g_live_browsers, bs);
    g_mutex_unlock(&g_live_browsers_lock);
    return bs;
}

static BrowserSession *ensure_session_struct(ToolContext *tc) {
    if (!tc->browser) {
        tc->browser = browser_session_new();
    }
    return tc->browser;
}

// ---------- Browser Executable Auto-Detection ----------

char *browser_find_executable(void) {
    const char *env = g_getenv("COLOSSEUM_BROWSER");
    if (env && *env && g_file_test(env, G_FILE_TEST_IS_REGULAR)) {
        return g_strdup(env);
    }
#ifdef _WIN32
    const char *pf86 = g_getenv("ProgramFiles(x86)");
    const char *pf = g_getenv("ProgramFiles");
    const char *local = g_getenv("LOCALAPPDATA");
    const char *rel_paths[] = {
        "Microsoft\\Edge\\Application\\msedge.exe",
        "Google\\Chrome\\Application\\chrome.exe",
        "BraveSoftware\\Brave-Browser\\Application\\brave.exe",
        "Chromium\\Application\\chrome.exe",
    };
    const char *roots[] = {pf86, pf, local};
    for (size_t r = 0; r < G_N_ELEMENTS(roots); r++) {
        if (!roots[r] || !*roots[r]) {
            continue;
        }
        for (size_t p = 0; p < G_N_ELEMENTS(rel_paths); p++) {
            g_autofree char *cand = g_build_filename(roots[r], rel_paths[p], NULL);
            if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
                return g_steal_pointer(&cand);
            }
        }
    }
    const char *path_names[] = {"msedge.exe", "chrome.exe", "chromium.exe", "brave.exe"};
    for (size_t i = 0; i < G_N_ELEMENTS(path_names); i++) {
        char *found = g_find_program_in_path(path_names[i]);
        if (found) {
            return found;
        }
    }
#elif defined(__APPLE__)
    static const char *const mac_paths[] = {
        "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
        "/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge",
        "/Applications/Brave Browser.app/Contents/MacOS/Brave Browser",
        "/Applications/Chromium.app/Contents/MacOS/Chromium",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(mac_paths); i++) {
        if (g_file_test(mac_paths[i], G_FILE_TEST_IS_EXECUTABLE)) {
            return g_strdup(mac_paths[i]);
        }
    }
    static const char *const names[] = {"chromium", "google-chrome", "microsoft-edge"};
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
        char *found = g_find_program_in_path(names[i]);
        if (found) {
            return found;
        }
    }
#else
    static const char *const names[] = {
        "chromium",
        "chromium-browser",
        "google-chrome",
        "google-chrome-stable",
        "microsoft-edge",
        "microsoft-edge-stable",
        "brave-browser",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
        char *found = g_find_program_in_path(names[i]);
        if (found) {
            return found;
        }
    }
    static const char *const abs_paths[] = {
        "/snap/bin/chromium",
        "/usr/bin/chromium",
        "/usr/bin/chromium-browser",
        "/usr/bin/google-chrome",
        "/usr/bin/microsoft-edge",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(abs_paths); i++) {
        if (g_file_test(abs_paths[i], G_FILE_TEST_IS_EXECUTABLE)) {
            return g_strdup(abs_paths[i]);
        }
    }
#endif
    return NULL;
}

// ---------- Loopback RFC 6455 WebSocket Client ----------

static void br_ensure_winsock(void) {
#ifdef _WIN32
    static gsize once = 0;
    if (g_once_init_enter(&once)) {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        g_once_init_leave(&once, 1);
    }
#endif
}

static void br_random_bytes(unsigned char *buf, size_t n) {
#ifdef _WIN32
    if (BCryptGenRandom(NULL, buf, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0) {
        return;
    }
#else
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        ssize_t got = read(fd, buf, n);
        close(fd);
        if (got == (ssize_t)n) {
            return;
        }
    }
#endif
    for (size_t i = 0; i < n; i++) {
        buf[i] = (unsigned char)g_random_int_range(0, 256);
    }
}

static bool parse_ws_url(const char *url, char **host_out, int *port_out, char **path_out) {
    if (!url || !g_str_has_prefix(url, "ws://")) {
        return false;
    }
    const char *p = url + 5;
    const char *slash = strchr(p, '/');
    g_autofree char *hostport = slash ? g_strndup(p, (size_t)(slash - p)) : g_strdup(p);
    const char *path = slash ? slash : "/";
    char *colon = strrchr(hostport, ':');
    if (!colon || !colon[1]) {
        return false;
    }
    *colon = '\0';
    int port = atoi(colon + 1);
    if (port <= 0 || port > 65535) {
        return false;
    }
    *host_out = g_strdup(hostport);
    *port_out = port;
    *path_out = g_strdup(path);
    return true;
}

static bool br_send_all(br_sock_t sock, const void *data, size_t len) {
    const unsigned char *p = data;
    while (len > 0) {
#ifdef _WIN32
        int sent = send(sock, (const char *)p, (int)MIN(len, 65536u), 0);
        if (sent <= 0) {
            return false;
        }
#else
        ssize_t sent = send(sock, p, MIN(len, 65536u), MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        if (sent <= 0) {
            return false;
        }
#endif
        p += sent;
        len -= (size_t)sent;
    }
    return true;
}

static int br_recv_more(BrowserSession *bs, const ToolContext *tc, gint64 deadline_us,
                        char **err_out) {
    for (;;) {
        if (br_cancelled(tc)) {
            if (err_out) {
                *err_out = g_strdup("browser cancelled");
            }
            return -1;
        }
        gint64 now = g_get_monotonic_time();
        if (deadline_us > 0 && now >= deadline_us) {
            if (err_out) {
                *err_out = g_strdup("browser timed out waiting for CDP response");
            }
            return -1;
        }
        int wait_ms = 50;
        if (deadline_us > 0) {
            gint64 rem_ms = (deadline_us - now) / 1000;
            if (rem_ms < wait_ms) {
                wait_ms = (int)MAX(1, rem_ms);
            }
        }
#ifdef _WIN32
        fd_set rset;
        FD_ZERO(&rset);
        FD_SET(bs->sock, &rset);
        struct timeval tv = {.tv_sec = wait_ms / 1000, .tv_usec = (wait_ms % 1000) * 1000};
        int pr = select(0, &rset, NULL, NULL, &tv);
        if (pr == 0) {
            continue;
        }
        if (pr < 0) {
            if (err_out) {
                *err_out = g_strdup("browser WebSocket select error");
            }
            return -1;
        }
#else
        struct pollfd pfd = {.fd = bs->sock, .events = POLLIN};
        int pr = poll(&pfd, 1, wait_ms);
        if (pr == 0) {
            continue;
        }
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (err_out) {
                *err_out = g_strdup_printf("browser WebSocket poll error: %s", g_strerror(errno));
            }
            return -1;
        }
#endif
        unsigned char tmp[16384];
#ifdef _WIN32
        int r = recv(bs->sock, (char *)tmp, (int)sizeof tmp, 0);
#else
        ssize_t r = recv(bs->sock, tmp, sizeof tmp, 0);
        if (r < 0 && errno == EINTR) {
            continue;
        }
#endif
        if (r <= 0) {
            if (err_out) {
                *err_out = g_strdup("browser WebSocket closed");
            }
            br_ws_close(bs);
            return -1;
        }
        g_byte_array_append(bs->ws_rx, tmp, (guint)r);
        return (int)r;
    }
}

static bool br_ws_send_frame(BrowserSession *bs, unsigned char opcode, const void *payload,
                             size_t len) {
    if (!bs || !bs->ws_open || bs->sock == BR_INVALID_SOCK) {
        return false;
    }
    unsigned char hdr[14];
    size_t hlen = 0;
    hdr[hlen++] = (unsigned char)(0x80u | (opcode & 0x0fu));
    if (len <= 125) {
        hdr[hlen++] = (unsigned char)(0x80u | len);
    } else if (len <= 65535) {
        hdr[hlen++] = (unsigned char)(0x80u | 126u);
        hdr[hlen++] = (unsigned char)((len >> 8) & 0xffu);
        hdr[hlen++] = (unsigned char)(len & 0xffu);
    } else {
        hdr[hlen++] = (unsigned char)(0x80u | 127u);
        uint64_t l64 = (uint64_t)len;
        for (int i = 7; i >= 0; i--) {
            hdr[hlen++] = (unsigned char)((l64 >> (i * 8)) & 0xffu);
        }
    }
    unsigned char mask[4];
    br_random_bytes(mask, 4);
    memcpy(hdr + hlen, mask, 4);
    hlen += 4;
    if (!br_send_all(bs->sock, hdr, hlen)) {
        return false;
    }
    if (len == 0) {
        return true;
    }
    const unsigned char *src = payload;
    unsigned char chunk[8192];
    size_t off = 0;
    while (off < len) {
        size_t n = MIN(len - off, sizeof chunk);
        for (size_t i = 0; i < n; i++) {
            chunk[i] = (unsigned char)(src[off + i] ^ mask[(off + i) & 3]);
        }
        if (!br_send_all(bs->sock, chunk, n)) {
            return false;
        }
        off += n;
    }
    return true;
}

static bool br_ws_read_text(BrowserSession *bs, const ToolContext *tc, gint64 deadline_us,
                            char **msg_out, char **err_out) {
    if (!bs->ws_frag) {
        bs->ws_frag = g_byte_array_new();
    }
    for (;;) {
        while (bs->ws_rx->len < 2) {
            if (br_recv_more(bs, tc, deadline_us, err_out) < 0) {
                return false;
            }
        }
        const unsigned char *buf = bs->ws_rx->data;
        bool fin = (buf[0] & 0x80u) != 0;
        unsigned char opcode = (unsigned char)(buf[0] & 0x0fu);
        bool masked = (buf[1] & 0x80u) != 0;
        uint64_t plen = (uint64_t)(buf[1] & 0x7fu);
        size_t hlen = 2;
        if (plen == 126) {
            while (bs->ws_rx->len < 4) {
                if (br_recv_more(bs, tc, deadline_us, err_out) < 0) {
                    return false;
                }
            }
            buf = bs->ws_rx->data;
            plen = ((uint64_t)buf[2] << 8) | (uint64_t)buf[3];
            hlen = 4;
        } else if (plen == 127) {
            while (bs->ws_rx->len < 10) {
                if (br_recv_more(bs, tc, deadline_us, err_out) < 0) {
                    return false;
                }
            }
            buf = bs->ws_rx->data;
            plen = 0;
            for (int i = 0; i < 8; i++) {
                plen = (plen << 8) | (uint64_t)buf[2 + i];
            }
            hlen = 10;
        }
        if (plen > BR_MAX_WS_PAYLOAD) {
            if (err_out) {
                *err_out = g_strdup("browser WebSocket frame exceeded 32 MiB limit");
            }
            br_ws_close(bs);
            return false;
        }
        size_t moff = hlen;
        if (masked) {
            hlen += 4;
        }
        while (bs->ws_rx->len < hlen + plen) {
            if (br_recv_more(bs, tc, deadline_us, err_out) < 0) {
                return false;
            }
        }
        buf = bs->ws_rx->data;
        g_autofree unsigned char *payload = g_malloc((size_t)plen + 1);
        if (plen > 0) {
            memcpy(payload, buf + hlen, (size_t)plen);
            if (masked) {
                const unsigned char *mk = buf + moff;
                for (size_t i = 0; i < (size_t)plen; i++) {
                    payload[i] ^= mk[i & 3];
                }
            }
        }
        payload[plen] = '\0';
        g_byte_array_remove_range(bs->ws_rx, 0, (guint)(hlen + plen));

        if (opcode == 0x9) { // Ping -> Pong
            br_ws_send_frame(bs, 0xA, payload, (size_t)plen);
            continue;
        }
        if (opcode == 0xA) { // Pong
            continue;
        }
        if (opcode == 0x8) { // Close
            br_ws_close(bs);
            if (err_out) {
                *err_out = g_strdup("browser CDP connection closed by remote");
            }
            return false;
        }
        if (opcode == 0x1 || opcode == 0x2) {
            g_byte_array_set_size(bs->ws_frag, 0);
            if (plen > 0) {
                g_byte_array_append(bs->ws_frag, payload, (guint)plen);
            }
            if (fin) {
                *msg_out = bs->ws_frag->len
                               ? g_strndup((const char *)bs->ws_frag->data, bs->ws_frag->len)
                               : g_strdup("");
                g_byte_array_set_size(bs->ws_frag, 0);
                bs->ws_in_frag = false;
                return true;
            }
            bs->ws_in_frag = true;
        } else if (opcode == 0x0 && bs->ws_in_frag) {
            if (bs->ws_frag->len + plen > BR_MAX_WS_PAYLOAD) {
                if (err_out) {
                    *err_out = g_strdup("browser fragmented message exceeded 32 MiB");
                }
                br_ws_close(bs);
                return false;
            }
            if (plen > 0) {
                g_byte_array_append(bs->ws_frag, payload, (guint)plen);
            }
            if (fin) {
                *msg_out = bs->ws_frag->len
                               ? g_strndup((const char *)bs->ws_frag->data, bs->ws_frag->len)
                               : g_strdup("");
                g_byte_array_set_size(bs->ws_frag, 0);
                bs->ws_in_frag = false;
                return true;
            }
        }
    }
}

static bool br_ws_connect(BrowserSession *bs, const ToolContext *tc, const char *ws_url,
                          char **err_out) {
    br_ensure_winsock();
    br_ws_close(bs);
    g_autofree char *host = NULL;
    g_autofree char *path = NULL;
    int port = 0;
    if (!parse_ws_url(ws_url, &host, &port, &path)) {
        if (err_out) {
            *err_out = g_strdup_printf("invalid CDP WebSocket URL: %s", ws_url ? ws_url : "");
        }
        return false;
    }

    br_sock_t sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == BR_INVALID_SOCK) {
        if (err_out) {
            *err_out = g_strdup("failed to create loopback socket");
        }
        return false;
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (g_str_equal(host, "localhost") || g_str_equal(host, "127.0.0.1")) {
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    } else if (inet_pton(AF_INET, host, &addr.sin_addr) != 1 ||
               (ntohl(addr.sin_addr.s_addr) >> 24) != 127) {
        br_close_sock(sock);
        if (err_out) {
            *err_out = g_strdup_printf("unsupported CDP host (loopback only): %s", host);
        }
        return false;
    }
    if (connect(sock, (struct sockaddr *)&addr, sizeof addr) != 0) {
        br_close_sock(sock);
        if (err_out) {
            *err_out = g_strdup_printf("failed to connect to CDP port %d", port);
        }
        return false;
    }

    unsigned char kbytes[16];
    br_random_bytes(kbytes, sizeof kbytes);
    g_autofree char *ws_key = g_base64_encode(kbytes, sizeof kbytes);
    g_autofree char *req =
        g_strdup_printf("GET %s HTTP/1.1\r\n"
                        "Host: %s:%d\r\n"
                        "Upgrade: websocket\r\n"
                        "Connection: Upgrade\r\n"
                        "Sec-WebSocket-Key: %s\r\n"
                        "Sec-WebSocket-Version: 13\r\n\r\n",
                        path, host, port, ws_key);
    if (!br_send_all(sock, req, strlen(req))) {
        br_close_sock(sock);
        if (err_out) {
            *err_out = g_strdup("failed to send WebSocket handshake");
        }
        return false;
    }

    g_autofree char *accept_src =
        g_strconcat(ws_key, "258EAFA5-E914-47DA-95CA-C5AB0DC85B11", NULL);
    GChecksum *sha = g_checksum_new(G_CHECKSUM_SHA1);
    g_checksum_update(sha, (const guchar *)accept_src, (gssize)strlen(accept_src));
    guint8 digest[20];
    gsize dlen = sizeof digest;
    g_checksum_get_digest(sha, digest, &dlen);
    g_checksum_free(sha);
    g_autofree char *expected_accept = g_base64_encode(digest, dlen);

    bs->sock = sock;
    g_byte_array_set_size(bs->ws_rx, 0);
    gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
    char *hdr_end = NULL;
    while (!hdr_end) {
        if (bs->ws_rx->len > 0) {
            g_autofree char *tmp = g_strndup((const char *)bs->ws_rx->data, bs->ws_rx->len);
            hdr_end = strstr(tmp, "\r\n\r\n");
            if (hdr_end) {
                size_t consumed = (size_t)(hdr_end - tmp) + 4;
                bool ok101 = g_str_has_prefix(tmp, "HTTP/1.1 101 ") ||
                             g_str_has_prefix(tmp, "HTTP/1.1 101\r\n");
                bool ok_accept = false;
                g_autofree char *hdr_only = g_strndup(tmp, (size_t)(hdr_end - tmp));
                g_auto(GStrv) hlines = g_strsplit(hdr_only, "\r\n", -1);
                for (char **hl = hlines; hl && *hl; hl++) {
                    if (g_ascii_strncasecmp(*hl, "Sec-WebSocket-Accept:", 21) == 0) {
                        const char *val = *hl + 21;
                        while (*val == ' ' || *val == '\t') {
                            val++;
                        }
                        if (g_str_equal(val, expected_accept)) {
                            ok_accept = true;
                        }
                        break;
                    }
                }
                g_byte_array_remove_range(bs->ws_rx, 0, (guint)consumed);
                if (!ok101 || !ok_accept) {
                    br_ws_close(bs);
                    if (err_out) {
                        *err_out = g_strdup("CDP server rejected WebSocket upgrade");
                    }
                    return false;
                }
                break;
            }
        }
        if (bs->ws_rx->len > 16384) {
            br_ws_close(bs);
            if (err_out) {
                *err_out = g_strdup("CDP handshake response too large");
            }
            return false;
        }
        if (br_recv_more(bs, tc, deadline, err_out) < 0) {
            br_ws_close(bs);
            return false;
        }
    }
    bs->ws_open = true;
    if (bs->ws_url != ws_url) {
        g_free(bs->ws_url);
        bs->ws_url = g_strdup(ws_url);
    }
    return true;
}

// ---------- CDP Event Handling & RPC ----------

static const char *br_jstr(JsonObject *o, const char *k) {
    if (!o || !json_object_has_member(o, k) || json_object_get_null_member(o, k)) {
        return NULL;
    }
    JsonNode *n = json_object_get_member(o, k);
    return (n && JSON_NODE_HOLDS_VALUE(n) && json_node_get_value_type(n) == G_TYPE_STRING)
               ? json_node_get_string(n)
               : NULL;
}

static char *br_json_to_str(JsonNode *n) {
    if (!n) {
        return g_strdup("null");
    }
    g_autoptr(JsonGenerator) gen = json_generator_new();
    json_generator_set_root(gen, n);
    return json_generator_to_data(gen, NULL);
}

static bool br_is_main_frame(const BrowserSession *bs, const char *frame_id) {
    return !bs->main_frame_id || !frame_id || g_str_equal(bs->main_frame_id, frame_id);
}

static void br_prune_stale_reqs(BrowserSession *bs, gint64 max_age_us) {
    if (!bs || !bs->inflight_reqs || g_hash_table_size(bs->inflight_reqs) == 0) {
        return;
    }
    gint64 now = g_get_monotonic_time();
    GHashTableIter iter;
    gpointer k, v;
    g_hash_table_iter_init(&iter, bs->inflight_reqs);
    while (g_hash_table_iter_next(&iter, &k, &v)) {
        gint64 started = v ? *(const gint64 *)v : 0;
        if (started > 0 && now - started > max_age_us) {
            g_hash_table_iter_remove(&iter);
        }
    }
}

static void br_handle_event(BrowserSession *bs, const char *method, JsonObject *params) {
    if (!bs || !method) {
        return;
    }
    gint64 now = g_get_monotonic_time();
    if (g_str_equal(method, "Page.loadEventFired")) {
        bs->load_fired = true;
        bs->page_loading = false;
        bs->last_net_activity_us = now;
        return;
    }
    if (!params) {
        return;
    }
    if (g_str_equal(method, "Page.frameStartedLoading")) {
        const char *fid = br_jstr(params, "frameId");
        if (br_is_main_frame(bs, fid)) {
            bs->page_loading = true;
            bs->load_fired = false;
        }
    } else if (g_str_equal(method, "Page.frameStoppedLoading")) {
        const char *fid = br_jstr(params, "frameId");
        if (br_is_main_frame(bs, fid)) {
            bs->page_loading = false;
            bs->load_fired = true;
            bs->last_net_activity_us = now;
        }
    } else if (g_str_equal(method, "Page.frameNavigated")) {
        if (json_object_has_member(params, "frame") &&
            JSON_NODE_HOLDS_OBJECT(json_object_get_member(params, "frame"))) {
            JsonObject *frame = json_object_get_object_member(params, "frame");
            const char *parent = br_jstr(frame, "parentId");
            if (!parent || !*parent) {
                const char *fid = br_jstr(frame, "id");
                if (fid && *fid) {
                    g_free(bs->main_frame_id);
                    bs->main_frame_id = g_strdup(fid);
                }
                const char *furl = br_jstr(frame, "url");
                if (furl && *furl) {
                    g_free(bs->current_url);
                    bs->current_url = g_strdup(furl);
                }
            }
        }
    } else if (g_str_equal(method, "Page.navigatedWithinDocument")) {
        const char *fid = br_jstr(params, "frameId");
        if (br_is_main_frame(bs, fid)) {
            bs->page_loading = false;
            bs->load_fired = true;
        }
        const char *nurl = br_jstr(params, "url");
        if (nurl && *nurl && br_is_main_frame(bs, fid)) {
            g_free(bs->current_url);
            bs->current_url = g_strdup(nurl);
        }
    } else if (g_str_equal(method, "Network.requestWillBeSent")) {
        const char *rid = br_jstr(params, "requestId");
        const char *rtype = br_jstr(params, "type");
        if (!rid || !*rid) {
            return;
        }
        if (rtype && (g_ascii_strcasecmp(rtype, "EventSource") == 0 ||
                      g_ascii_strcasecmp(rtype, "WebSocket") == 0 ||
                      g_ascii_strcasecmp(rtype, "Ping") == 0)) {
            return;
        }
        if (json_object_has_member(params, "request") &&
            JSON_NODE_HOLDS_OBJECT(json_object_get_member(params, "request"))) {
            JsonObject *req = json_object_get_object_member(params, "request");
            const char *rurl = br_jstr(req, "url");
            if (rurl && (g_str_has_prefix(rurl, "data:") || g_str_has_prefix(rurl, "blob:") ||
                         g_str_has_prefix(rurl, "about:") ||
                         g_str_has_prefix(rurl, "javascript:"))) {
                return;
            }
            if (json_object_has_member(req, "headers") &&
                JSON_NODE_HOLDS_OBJECT(json_object_get_member(req, "headers"))) {
                JsonObject *hdrs = json_object_get_object_member(req, "headers");
                GList *members = json_object_get_members(hdrs);
                bool is_sse = false;
                for (GList *l = members; l; l = l->next) {
                    const char *hk = l->data;
                    if (hk && g_ascii_strcasecmp(hk, "accept") == 0) {
                        const char *hv = br_jstr(hdrs, hk);
                        if (hv) {
                            g_autofree char *low = g_ascii_strdown(hv, -1);
                            if (strstr(low, "text/event-stream") != NULL) {
                                is_sse = true;
                                break;
                            }
                        }
                    }
                }
                g_list_free(members);
                if (is_sse) {
                    return;
                }
            }
        }
        gint64 *ts = g_new(gint64, 1);
        *ts = now;
        g_hash_table_replace(bs->inflight_reqs, g_strdup(rid), ts);
        bs->last_net_activity_us = now;
    } else if (g_str_equal(method, "Network.loadingFinished")) {
        const char *rid = br_jstr(params, "requestId");
        if (rid && g_hash_table_remove(bs->inflight_reqs, rid)) {
            bs->last_net_activity_us = now;
        }
    } else if (g_str_equal(method, "Runtime.consoleAPICalled")) {
        const char *ctype = br_jstr(params, "type");
        GString *line = g_string_new(NULL);
        g_string_append_printf(line, "[%s]", ctype ? ctype : "log");
        if (json_object_has_member(params, "args") &&
            JSON_NODE_HOLDS_ARRAY(json_object_get_member(params, "args"))) {
            JsonArray *args = json_object_get_array_member(params, "args");
            for (guint i = 0; args && i < json_array_get_length(args); i++) {
                JsonObject *a = json_array_get_object_element(args, i);
                if (!a) continue;
                const char *desc = br_jstr(a, "description");
                if (desc && *desc) {
                    g_string_append_printf(line, " %s", desc);
                } else if (json_object_has_member(a, "value") &&
                           !json_object_get_null_member(a, "value")) {
                    g_autofree char *vs = br_json_to_str(json_object_get_member(a, "value"));
                    g_string_append_printf(line, " %s", vs ? vs : "");
                } else {
                    const char *t = br_jstr(a, "type");
                    g_string_append_printf(line, " (%s)", t ? t : "value");
                }
            }
        }
        br_push_console_log(bs, g_string_free(line, false));
    } else if (g_str_equal(method, "Runtime.exceptionThrown")) {
        JsonObject *det =
            (json_object_has_member(params, "exceptionDetails") &&
             JSON_NODE_HOLDS_OBJECT(json_object_get_member(params, "exceptionDetails")))
                ? json_object_get_object_member(params, "exceptionDetails")
                : NULL;
        const char *txt = det ? br_jstr(det, "text") : "uncaught exception";
        const char *ex_desc = NULL;
        if (det && json_object_has_member(det, "exception") &&
            JSON_NODE_HOLDS_OBJECT(json_object_get_member(det, "exception"))) {
            ex_desc = br_jstr(json_object_get_object_member(det, "exception"), "description");
        }
        br_push_console_log(bs,
                            g_strdup_printf("[exception] %s%s%s", txt ? txt : "exception",
                                            (ex_desc && *ex_desc) ? ": " : "",
                                            ex_desc ? ex_desc : ""));
    } else if (g_str_equal(method, "Network.loadingFailed")) {
        const char *rid = br_jstr(params, "requestId");
        if (rid && g_hash_table_remove(bs->inflight_reqs, rid)) {
            bs->last_net_activity_us = now;
        }
        const char *err_txt = br_jstr(params, "errorText");
        const char *type = br_jstr(params, "type");
        ring_push(bs->network_errors,
                  g_strdup_printf("[net-fail %s] %s", type ? type : "req",
                                  err_txt ? err_txt : "failed"));
    } else if (g_str_equal(method, "Network.responseReceived")) {
        const char *rid = br_jstr(params, "requestId");
        if (json_object_has_member(params, "response") &&
            JSON_NODE_HOLDS_OBJECT(json_object_get_member(params, "response"))) {
            JsonObject *resp = json_object_get_object_member(params, "response");
            gint64 status =
                json_object_has_member(resp, "status") ? json_object_get_int_member(resp, "status") : 0;
            const char *mime = br_jstr(resp, "mimeType");
            if (rid && (status == 101 ||
                        (mime && g_ascii_strcasecmp(mime, "text/event-stream") == 0))) {
                if (g_hash_table_remove(bs->inflight_reqs, rid)) {
                    bs->last_net_activity_us = now;
                }
            }
            if (status >= 400) {
                const char *url = br_jstr(resp, "url");
                ring_push(bs->network_errors,
                          g_strdup_printf("[http %d] %s", (int)status, url ? url : ""));
            }
        }
    }
}

static bool br_cdp_call(BrowserSession *bs, const ToolContext *tc, const char *method,
                        const char *params_json, int timeout_ms, JsonNode **result_out,
                        char **err_out) {
    if (result_out) {
        *result_out = NULL;
    }
    if (!bs || !bs->ws_open) {
        if (err_out) {
            *err_out = g_strdup("browser session not connected");
        }
        return false;
    }
    int id = bs->next_id++;
    g_autofree char *frame = g_strdup_printf("{\"id\":%d,\"method\":\"%s\",\"params\":%s}", id,
                                             method, (params_json && *params_json) ? params_json : "{}");
    if (!br_ws_send_frame(bs, 0x1, frame, strlen(frame))) {
        br_ws_close(bs);
        if (err_out) {
            *err_out = g_strdup("failed to send CDP command");
        }
        return false;
    }
    gint64 deadline = g_get_monotonic_time() + (gint64)timeout_ms * 1000;
    for (;;) {
        g_autofree char *msg = NULL;
        if (!br_ws_read_text(bs, tc, deadline, &msg, err_out)) {
            return false;
        }
        g_autoptr(JsonParser) p = json_parser_new();
        if (!json_parser_load_from_data(p, msg, -1, NULL)) {
            continue;
        }
        JsonNode *root = json_parser_get_root(p);
        if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
            continue;
        }
        JsonObject *ro = json_node_get_object(root);
        if (json_object_has_member(ro, "id")) {
            gint64 rid = json_object_get_int_member(ro, "id");
            if (rid == (gint64)id) {
                if (json_object_has_member(ro, "error") &&
                    JSON_NODE_HOLDS_OBJECT(json_object_get_member(ro, "error"))) {
                    JsonObject *eo = json_object_get_object_member(ro, "error");
                    const char *emsg = br_jstr(eo, "message");
                    if (err_out) {
                        *err_out = g_strdup(emsg ? emsg : "CDP error");
                    }
                    return false;
                }
                if (result_out && json_object_has_member(ro, "result")) {
                    *result_out = json_node_copy(json_object_get_member(ro, "result"));
                }
                return true;
            }
            continue;
        }
        const char *emethod = br_jstr(ro, "method");
        if (emethod) {
            JsonObject *params = (json_object_has_member(ro, "params") &&
                                  JSON_NODE_HOLDS_OBJECT(json_object_get_member(ro, "params")))
                                     ? json_object_get_object_member(ro, "params")
                                     : NULL;
            br_handle_event(bs, emethod, params);
        }
    }
}

static bool br_yielded(const ToolContext *tc) {
    return tc && tc->should_yield && tc->should_yield(tc->yield_userdata);
}

static bool br_sock_readable_now(br_sock_t sock) {
    if (sock == BR_INVALID_SOCK) {
        return false;
    }
#ifdef _WIN32
    fd_set rset;
    FD_ZERO(&rset);
    FD_SET(sock, &rset);
    struct timeval tv = {.tv_sec = 0, .tv_usec = 0};
    return select(0, &rset, NULL, NULL, &tv) > 0;
#else
    struct pollfd pfd = {.fd = sock, .events = POLLIN};
    return poll(&pfd, 1, 0) > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0;
#endif
}

static void br_dispatch_json_msg(BrowserSession *bs, const char *msg) {
    if (!bs || !msg || !*msg) {
        return;
    }
    g_autoptr(JsonParser) p = json_parser_new();
    if (!json_parser_load_from_data(p, msg, -1, NULL)) {
        return;
    }
    JsonNode *root = json_parser_get_root(p);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        return;
    }
    JsonObject *ro = json_node_get_object(root);
    const char *em = br_jstr(ro, "method");
    if (em) {
        JsonObject *params = (json_object_has_member(ro, "params") &&
                              JSON_NODE_HOLDS_OBJECT(json_object_get_member(ro, "params")))
                                 ? json_object_get_object_member(ro, "params")
                                 : NULL;
        br_handle_event(bs, em, params);
    }
}

static void br_drain_events(BrowserSession *bs, const ToolContext *tc) {
    if (!bs || !bs->ws_open) {
        return;
    }
    gint64 cap_end = g_get_monotonic_time() + 200 * 1000;
    for (int i = 0; i < 256 && bs->ws_open && !br_cancelled(tc) &&
                    g_get_monotonic_time() < cap_end;
         i++) {
        if (bs->ws_rx->len == 0 && !br_sock_readable_now(bs->sock)) {
            break;
        }
        gint64 slice_end = g_get_monotonic_time() + 20 * 1000;
        g_autofree char *msg = NULL;
        g_autofree char *err = NULL;
        if (!br_ws_read_text(bs, tc, slice_end, &msg, &err)) {
            break;
        }
        br_dispatch_json_msg(bs, msg);
    }
}

static void br_pump_events(BrowserSession *bs, const ToolContext *tc, int wait_ms,
                           bool stop_on_load) {
    gint64 deadline = g_get_monotonic_time() + (gint64)wait_ms * 1000;
    while (g_get_monotonic_time() < deadline && !br_cancelled(tc) && !br_yielded(tc) &&
           bs->ws_open) {
        if (stop_on_load && bs->load_fired) {
            return;
        }
        gint64 now = g_get_monotonic_time();
        gint64 slice_end = MIN(deadline, now + 50000);
        g_autofree char *msg = NULL;
        g_autofree char *err = NULL;
        if (!br_ws_read_text(bs, tc, slice_end, &msg, &err)) {
            if (!bs->ws_open) {
                return;
            }
            continue;
        }
        br_dispatch_json_msg(bs, msg);
    }
}

static bool br_enable_domains(BrowserSession *bs, const ToolContext *tc, char **err_out) {
    JsonNode *res = NULL;
    if (!br_cdp_call(bs, tc, "Page.enable", "{}", 10000, &res, err_out)) {
        if (res) json_node_free(res);
        return false;
    }
    if (res) json_node_free(res);
    br_cdp_call(bs, tc, "Runtime.enable", "{}", 10000, NULL, NULL);
    br_cdp_call(bs, tc, "Network.enable", "{}", 10000, NULL, NULL);
    g_autofree char *vp = g_strdup_printf(
        "{\"width\":%d,\"height\":%d,\"deviceScaleFactor\":%d,\"mobile\":%s}", bs->width,
        bs->height, bs->mobile ? 2 : 1, bs->mobile ? "true" : "false");
    br_cdp_call(bs, tc, "Emulation.setDeviceMetricsOverride", vp, 10000, NULL, NULL);
    return true;
}

bool browser_attach_ws_for_test(ToolContext *tc, const char *ws_url, char **err_out) {
    if (!tc || !ws_url) {
        return false;
    }
    BrowserSession *bs = ensure_session_struct(tc);
    if (!br_ws_connect(bs, tc, ws_url, err_out)) {
        return false;
    }
    return br_enable_domains(bs, tc, err_out);
}

// ---------- Launching Headless Chromium ----------

static size_t br_curl_write_cb(char *ptr, size_t size, size_t nmemb, void *ud) {
    GString *buf = ud;
    size_t n = size * nmemb;
    if (buf->len + n > 512 * 1024) {
        return 0;
    }
    g_string_append_len(buf, ptr, (gssize)n);
    return n;
}

static char *br_fetch_page_ws_url(int port) {
    const char *endpoints[] = {"/json/list", "/json/new?about:blank"};
    for (size_t e = 0; e < G_N_ELEMENTS(endpoints); e++) {
        CURL *curl = curl_easy_init();
        if (!curl) {
            return NULL;
        }
        g_autoptr(GString) buf = g_string_new(NULL);
        g_autofree char *url = g_strdup_printf("http://127.0.0.1:%d%s", port, endpoints[e]);
        curl_easy_setopt(curl, CURLOPT_URL, url);
        curl_easy_setopt(curl, CURLOPT_PROXY, "");
        if (e == 1) {
            curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");
        }
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, br_curl_write_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, buf);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 4000L);
        CURLcode rc = curl_easy_perform(curl);
        curl_easy_cleanup(curl);
        if (rc != CURLE_OK || buf->len == 0) {
            continue;
        }
        g_autoptr(JsonParser) p = json_parser_new();
        if (!json_parser_load_from_data(p, buf->str, (gssize)buf->len, NULL)) {
            continue;
        }
        JsonNode *root = json_parser_get_root(p);
        if (root && JSON_NODE_HOLDS_ARRAY(root)) {
            JsonArray *arr = json_node_get_array(root);
            for (guint i = 0; arr && i < json_array_get_length(arr); i++) {
                JsonObject *o = json_array_get_object_element(arr, i);
                const char *type = br_jstr(o, "type");
                const char *ws = br_jstr(o, "webSocketDebuggerUrl");
                if (type && g_str_equal(type, "page") && ws && *ws) {
                    return g_strdup(ws);
                }
            }
        } else if (root && JSON_NODE_HOLDS_OBJECT(root)) {
            const char *ws = br_jstr(json_node_get_object(root), "webSocketDebuggerUrl");
            if (ws && *ws) {
                return g_strdup(ws);
            }
        }
    }
    return NULL;
}

static bool br_ensure_launched(ToolContext *tc, char **err_out) {
    BrowserSession *bs = ensure_session_struct(tc);
    if (bs->ws_open) {
        return true;
    }
    if (bs->ws_url && br_ws_connect(bs, tc, bs->ws_url, NULL)) {
        return br_enable_domains(bs, tc, err_out);
    }
    // Reconnect failed: terminate/reap any prior browser process, close handles, and remove old
    // profile dir before launching a fresh instance.
    br_kill_process_only(bs);
    g_clear_pointer(&bs->ws_url, g_free);
    if (bs->profile_dir) {
        br_rm_tree(bs->profile_dir);
        g_clear_pointer(&bs->profile_dir, g_free);
    }

    g_free(bs->exe_path);
    bs->exe_path = browser_find_executable();
    if (!bs->exe_path) {
        if (err_out) {
            *err_out = g_strdup(
                "No Chromium-based browser found (checked Edge, Chrome, Brave, Chromium). "
                "Install one or set COLOSSEUM_BROWSER=/path/to/browser, or use a Playwright MCP "
                "server via &mcp.");
        }
        return false;
    }

    gint seq = g_atomic_int_add(&g_browser_seq, 1) + 1;
    g_free(bs->profile_dir);
    bs->profile_dir = g_strdup_printf("%s%ccolosseum-browser-%d-%d", g_get_tmp_dir(),
                                      G_DIR_SEPARATOR, br_pid(), seq);
    g_mkdir_with_parents(bs->profile_dir, 0700);

    g_autofree char *user_data_arg = g_strdup_printf("--user-data-dir=%s", bs->profile_dir);
    g_autofree char *win_sz_arg = g_strdup_printf("--window-size=%d,%d", bs->width, bs->height);
    int debug_port = 0;
    g_autoptr(GString) stderr_buf = g_string_new(NULL);

#ifdef _WIN32
    g_autofree char *log_path = g_build_filename(bs->profile_dir, "chromium-stderr.log", NULL);
    g_autofree gunichar2 *wlog = g_utf8_to_utf16(log_path, -1, NULL, NULL, NULL);
    SECURITY_ATTRIBUTES sa = {.nLength = sizeof sa, .bInheritHandle = TRUE};
    HANDLE h_log_w = CreateFileW((LPCWSTR)wlog, GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa,
                                 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h_log_w == INVALID_HANDLE_VALUE) {
        if (err_out) {
            *err_out = g_strdup("failed to create browser stderr log");
        }
        return false;
    }

    GString *cmd = g_string_new(NULL);
    g_string_append_printf(
        cmd,
        "\"%s\" --headless=new --remote-debugging-port=0 --remote-allow-origins=* "
        "\"%s\" --no-first-run --no-default-browser-check --disable-background-networking "
        "--disable-sync --disable-gpu \"%s\" about:blank",
        bs->exe_path, user_data_arg, win_sz_arg);
    g_autofree gunichar2 *wcmd = g_utf8_to_utf16(cmd->str, -1, NULL, NULL, NULL);
    g_string_free(cmd, true);

    HANDLE h_nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    STARTUPINFOW si = {.cb = sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = h_log_w;
    si.hStdError = h_log_w;
    si.hStdInput = (h_nul != INVALID_HANDLE_VALUE) ? h_nul : INVALID_HANDLE_VALUE;
    PROCESS_INFORMATION pi = {0};
    BOOL ok = CreateProcessW(NULL, (LPWSTR)wcmd, NULL, NULL, TRUE,
                             CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP | CREATE_SUSPENDED, NULL,
                             NULL, &si, &pi);
    CloseHandle(h_log_w);
    if (h_nul != INVALID_HANDLE_VALUE) {
        CloseHandle(h_nul);
    }
    if (!ok) {
        DWORD le = GetLastError();
        if (err_out) {
            *err_out = g_strdup_printf("failed to launch browser (Win32 error %lu)",
                                       (unsigned long)le);
        }
        return false;
    }
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jli = {0};
        jli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jli, sizeof jli);
        AssignProcessToJobObject(job, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    bs->proc = pi.hProcess;
    bs->job = job;
    bs->stderr_r = NULL;

    gint64 deadline = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;
    while (g_get_monotonic_time() < deadline && !br_cancelled(tc)) {
        g_autofree char *fdata = NULL;
        gsize flen = 0;
        if (g_file_get_contents(log_path, &fdata, &flen, NULL) && fdata && flen > 0) {
            g_string_assign(stderr_buf, fdata);
        }
        const char *marker = strstr(stderr_buf->str, "DevTools listening on ws://127.0.0.1:");
        if (marker) {
            debug_port = atoi(marker + strlen("DevTools listening on ws://127.0.0.1:"));
            if (debug_port > 0) {
                break;
            }
        }
        if (WaitForSingleObject(bs->proc, 25) == WAIT_OBJECT_0) {
            break;
        }
    }
#else
    g_autofree char *log_path = g_build_filename(bs->profile_dir, "chromium-stderr.log", NULL);
    int logfd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (logfd < 0) {
        if (err_out) {
            *err_out = g_strdup("failed to create browser stderr log");
        }
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(logfd);
        if (err_out) {
            *err_out = g_strdup("fork failed launching browser");
        }
        return false;
    }
    if (pid == 0) {
        setsid();
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            close(dn);
        }
        dup2(logfd, STDOUT_FILENO);
        dup2(logfd, STDERR_FILENO);
        close(logfd);
        const char *argv[14];
        int ac = 0;
        argv[ac++] = bs->exe_path;
        argv[ac++] = "--headless=new";
        argv[ac++] = "--remote-debugging-port=0";
        argv[ac++] = "--remote-allow-origins=*";
        argv[ac++] = user_data_arg;
        argv[ac++] = "--no-first-run";
        argv[ac++] = "--no-default-browser-check";
        argv[ac++] = "--disable-background-networking";
        argv[ac++] = "--disable-sync";
        argv[ac++] = "--disable-gpu";
        if (geteuid() == 0) {
            argv[ac++] = "--no-sandbox";
        }
        argv[ac++] = win_sz_arg;
        argv[ac++] = "about:blank";
        argv[ac++] = NULL;
        execv(bs->exe_path, (char *const *)argv);
        _exit(127);
    }
    close(logfd);
    bs->pid = pid;
    bs->stderr_r = -1;

    gint64 deadline = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;
    while (g_get_monotonic_time() < deadline && !br_cancelled(tc)) {
        g_autofree char *fdata = NULL;
        gsize flen = 0;
        if (g_file_get_contents(log_path, &fdata, &flen, NULL) && fdata && flen > 0) {
            g_string_assign(stderr_buf, fdata);
        }
        const char *marker = strstr(stderr_buf->str, "DevTools listening on ws://127.0.0.1:");
        if (marker) {
            debug_port = atoi(marker + strlen("DevTools listening on ws://127.0.0.1:"));
            if (debug_port > 0) {
                break;
            }
        }
        int st = 0;
        if (waitpid(bs->pid, &st, WNOHANG) == bs->pid) {
            bs->pid = -1;
            break;
        }
        g_usleep(30000);
    }
#endif

    if (debug_port <= 0) {
        if (err_out) {
            *err_out = g_strdup_printf("browser did not expose CDP port%s%s",
                                       stderr_buf->len ? ": " : "",
                                       stderr_buf->len ? stderr_buf->str : "");
        }
        browser_session_free(tc->browser);
        tc->browser = NULL;
        return false;
    }

    g_autofree char *page_ws = NULL;
    for (int attempt = 0; attempt < 15 && !page_ws; attempt++) {
        page_ws = br_fetch_page_ws_url(debug_port);
        if (!page_ws) {
            g_usleep(100000);
        }
    }
    if (!page_ws) {
        if (err_out) {
            *err_out = g_strdup("failed to discover browser page WebSocket target");
        }
        browser_session_free(tc->browser);
        tc->browser = NULL;
        return false;
    }
    if (!br_ws_connect(bs, tc, page_ws, err_out)) {
        browser_session_free(tc->browser);
        tc->browser = NULL;
        return false;
    }
    if (!br_enable_domains(bs, tc, err_out)) {
        browser_session_free(tc->browser);
        tc->browser = NULL;
        return false;
    }
    return true;
}

// ---------- JS Eval Helper ----------

static char *br_json_escape_str(const char *s) {
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_array(b);
    json_builder_add_string_value(b, s ? s : "");
    json_builder_end_array(b);
    g_autoptr(JsonGenerator) g = json_generator_new();
    g_autoptr(JsonNode) r = json_builder_get_root(b);
    json_generator_set_root(g, r);
    g_autofree char *arr = json_generator_to_data(g, NULL);
    size_t len = arr ? strlen(arr) : 0;
    if (len >= 2 && arr[0] == '[' && arr[len - 1] == ']') {
        return g_strndup(arr + 1, len - 2);
    }
    return g_strdup("\"\"");
}

static char *br_format_exception_details(JsonObject *ed) {
    if (!ed) {
        return g_strdup("JS exception");
    }
    const char *txt = br_jstr(ed, "text");
    const char *ex_desc = NULL;
    g_autofree char *ex_val = NULL;
    if (json_object_has_member(ed, "exception") &&
        JSON_NODE_HOLDS_OBJECT(json_object_get_member(ed, "exception"))) {
        JsonObject *ex = json_object_get_object_member(ed, "exception");
        ex_desc = br_jstr(ex, "description");
        if ((!ex_desc || !*ex_desc) && json_object_has_member(ex, "value")) {
            JsonNode *vn = json_object_get_member(ex, "value");
            if (vn && JSON_NODE_HOLDS_VALUE(vn) &&
                json_node_get_value_type(vn) == G_TYPE_STRING) {
                ex_val = g_strdup(json_node_get_string(vn));
            } else {
                ex_val = br_json_to_str(vn);
            }
        }
    }
    const char *detail = (ex_desc && *ex_desc) ? ex_desc : (ex_val && *ex_val ? ex_val : NULL);
    if (detail) {
        if (txt && *txt && g_ascii_strcasecmp(txt, "Uncaught") != 0 && !strstr(detail, txt)) {
            return g_strdup_printf("%s: %s", txt, detail);
        }
        return g_strdup(detail);
    }
    if (json_object_has_member(ed, "lineNumber")) {
        gint64 ln = json_object_get_int_member(ed, "lineNumber") + 1;
        gint64 col = json_object_has_member(ed, "columnNumber")
                         ? json_object_get_int_member(ed, "columnNumber") + 1
                         : 1;
        return g_strdup_printf("%s (line %" G_GINT64_FORMAT ", col %" G_GINT64_FORMAT ")",
                               (txt && *txt) ? txt : "JS exception", ln, col);
    }
    return g_strdup((txt && *txt) ? txt : "JS exception");
}

static bool br_is_serialize_error(const char *msg) {
    if (!msg || !*msg) {
        return false;
    }
    g_autofree char *low = g_ascii_strdown(msg, -1);
    return strstr(low, "object reference chain is too long") != NULL ||
           strstr(low, "could not serialize") != NULL ||
           strstr(low, "cannot be serialized") != NULL ||
           strstr(low, "circular") != NULL;
}

static char *br_build_eval_params(const char *expr, bool return_by_value, bool repl_mode) {
    g_autofree char *qexpr = br_json_escape_str(expr);
    return g_strdup_printf(
        "{\"expression\":%s,\"returnByValue\":%s,\"awaitPromise\":true,"
        "\"includeCommandLineAPI\":true,\"replMode\":%s}",
        qexpr, return_by_value ? "true" : "false", repl_mode ? "true" : "false");
}

static char *br_preview_remote_object(BrowserSession *bs, const ToolContext *tc,
                                      JsonObject *rv, int timeout_ms) {
    if (!rv) {
        return g_strdup("undefined");
    }
    const char *oid = br_jstr(rv, "objectId");
    const char *desc = br_jstr(rv, "description");
    const char *cls = br_jstr(rv, "className");
    const char *t = br_jstr(rv, "type");
    char *out = NULL;
    if (oid && *oid) {
        static const char *const PREVIEW_FN =
            "function() {"
            "  const v = this;"
            "  if (v === null) return 'null';"
            "  if (v === undefined) return 'undefined';"
            "  if (typeof v === 'bigint') return v.toString() + 'n';"
            "  if (typeof v === 'symbol') return v.toString();"
            "  if (typeof v === 'function') return v.toString().slice(0, 400);"
            "  if (v instanceof Error) return v.stack || (v.name + ': ' + v.message);"
            "  if (typeof Element !== 'undefined' && v instanceof Element) {"
            "    const tag = v.tagName.toLowerCase();"
            "    const id = v.id ? '#' + v.id : '';"
            "    const cl = (typeof v.className === 'string' && v.className.trim())"
            "      ? '.' + v.className.trim().split(/\\s+/).slice(0, 3).join('.') : '';"
            "    const tx = (v.textContent || '').trim().replace(/\\s+/g, ' ').slice(0, 120);"
            "    return '<' + tag + id + cl + '>' + (tx ? ' ' + JSON.stringify(tx) : '');"
            "  }"
            "  if (typeof NodeList !== 'undefined' && (v instanceof NodeList || v instanceof HTMLCollection)) {"
            "    return v.constructor.name + '(' + v.length + ') [' + Array.from(v).slice(0, 10).map(e =>"
            "      e && e.tagName ? e.tagName.toLowerCase() + (e.id ? '#' + e.id : '') : String(e)).join(', ') +"
            "      (v.length > 10 ? ', ...' : '') + ']';"
            "  }"
            "  const seen = new WeakSet();"
            "  try {"
            "    return JSON.stringify(v, (k, val) => {"
            "      if (typeof val === 'bigint') return val.toString() + 'n';"
            "      if (typeof Element !== 'undefined' && val instanceof Element) {"
            "        return '<' + val.tagName.toLowerCase() + (val.id ? '#' + val.id : '') + '>';"
            "      }"
            "      if (typeof val === 'function') return '[Function ' + (val.name || 'anonymous') + ']';"
            "      if (val && typeof val === 'object') {"
            "        if (seen.has(val)) return '[Circular]';"
            "        seen.add(val);"
            "      }"
            "      return val;"
            "    }, 2);"
            "  } catch (e) {"
            "    return Object.prototype.toString.call(v);"
            "  }"
            "}";
        g_autofree char *qoid = br_json_escape_str(oid);
        g_autofree char *qfn = br_json_escape_str(PREVIEW_FN);
        g_autofree char *params = g_strdup_printf(
            "{\"objectId\":%s,\"functionDeclaration\":%s,\"returnByValue\":true}", qoid, qfn);
        JsonNode *pres = NULL;
        if (br_cdp_call(bs, tc, "Runtime.callFunctionOn", params, MIN(timeout_ms, 5000), &pres,
                        NULL) &&
            pres && JSON_NODE_HOLDS_OBJECT(pres)) {
            JsonObject *po = json_node_get_object(pres);
            if (json_object_has_member(po, "result") &&
                JSON_NODE_HOLDS_OBJECT(json_object_get_member(po, "result"))) {
                JsonObject *pr = json_object_get_object_member(po, "result");
                if (json_object_has_member(pr, "value")) {
                    JsonNode *vn = json_object_get_member(pr, "value");
                    if (vn && JSON_NODE_HOLDS_VALUE(vn) &&
                        json_node_get_value_type(vn) == G_TYPE_STRING) {
                        out = g_strdup(json_node_get_string(vn));
                    } else {
                        out = br_json_to_str(vn);
                    }
                }
            }
        }
        if (pres) {
            json_node_free(pres);
        }
        g_autofree char *rel = g_strdup_printf("{\"objectId\":%s}", qoid);
        br_cdp_call(bs, tc, "Runtime.releaseObject", rel, 3000, NULL, NULL);
    }
    if (!out) {
        out = g_strdup((desc && *desc) ? desc : ((cls && *cls) ? cls : (t ? t : "undefined")));
    }
    return out;
}

static bool br_eval_js(BrowserSession *bs, const ToolContext *tc, const char *expr, int timeout_ms,
                       char **val_out, char **err_out) {
    g_autofree char *qexpr = br_json_escape_str(expr);
    g_autofree char *params = g_strdup_printf(
        "{\"expression\":%s,\"returnByValue\":true,\"awaitPromise\":true}", qexpr);
    JsonNode *res = NULL;
    if (!br_cdp_call(bs, tc, "Runtime.evaluate", params, timeout_ms, &res, err_out)) {
        if (res) json_node_free(res);
        return false;
    }
    bool ok = true;
    if (res && JSON_NODE_HOLDS_OBJECT(res)) {
        JsonObject *ro = json_node_get_object(res);
        if (json_object_has_member(ro, "exceptionDetails") &&
            JSON_NODE_HOLDS_OBJECT(json_object_get_member(ro, "exceptionDetails"))) {
            JsonObject *ed = json_object_get_object_member(ro, "exceptionDetails");
            if (err_out) {
                *err_out = br_format_exception_details(ed);
            }
            ok = false;
        } else if (val_out && json_object_has_member(ro, "result") &&
                   JSON_NODE_HOLDS_OBJECT(json_object_get_member(ro, "result"))) {
            JsonObject *rv = json_object_get_object_member(ro, "result");
            if (json_object_has_member(rv, "value")) {
                JsonNode *vn = json_object_get_member(rv, "value");
                if (vn && JSON_NODE_HOLDS_VALUE(vn) &&
                    json_node_get_value_type(vn) == G_TYPE_STRING) {
                    *val_out = g_strdup(json_node_get_string(vn));
                } else {
                    *val_out = br_json_to_str(vn);
                }
            } else {
                const char *desc = br_jstr(rv, "description");
                const char *t = br_jstr(rv, "type");
                *val_out = g_strdup(desc ? desc : (t ? t : "undefined"));
            }
        }
    }
    if (res) {
        json_node_free(res);
    }
    return ok;
}

static bool br_eval_console(BrowserSession *bs, const ToolContext *tc, const char *code,
                            int timeout_ms, char **out_val, char **err_out) {
    if (out_val) {
        *out_val = NULL;
    }
    if (err_out) {
        *err_out = NULL;
    }
    if (!bs || !bs->ws_open) {
        if (err_out) {
            *err_out = g_strdup("browser session not connected");
        }
        return false;
    }

    br_drain_events(bs, tc);
    guint64 seq_before = bs->console_seq;

    bool repl_mode = true;
    g_autofree char *wrapped = NULL;
    const char *active_expr = code ? code : "";
    bool need_object_preview = false;
    bool eval_ok = true;
    g_autofree char *eval_err = NULL;
    JsonNode *res = NULL;

    // Attempt 1: exact expression with DevTools Command Line API + replMode (top-level await)
    {
        g_autofree char *params = br_build_eval_params(active_expr, true, repl_mode);
        g_autofree char *cerr = NULL;
        if (!br_cdp_call(bs, tc, "Runtime.evaluate", params, timeout_ms, &res, &cerr)) {
            if (br_is_serialize_error(cerr)) {
                need_object_preview = true;
            } else {
                eval_ok = false;
                eval_err = g_steal_pointer(&cerr);
            }
        }
    }

    // Retry wrapped in async IIFE on top-level `return` statement
    if (eval_ok && !need_object_preview && res && JSON_NODE_HOLDS_OBJECT(res)) {
        JsonObject *ro = json_node_get_object(res);
        if (json_object_has_member(ro, "exceptionDetails") &&
            JSON_NODE_HOLDS_OBJECT(json_object_get_member(ro, "exceptionDetails"))) {
            g_autofree char *ex =
                br_format_exception_details(json_object_get_object_member(ro, "exceptionDetails"));
            if (ex && strstr(ex, "Illegal return statement") != NULL) {
                json_node_free(res);
                res = NULL;
                wrapped = g_strdup_printf("(async () => {\n%s\n})()", active_expr);
                active_expr = wrapped;
                repl_mode = false;
                g_autofree char *params = br_build_eval_params(active_expr, true, repl_mode);
                g_autofree char *cerr = NULL;
                if (!br_cdp_call(bs, tc, "Runtime.evaluate", params, timeout_ms, &res, &cerr)) {
                    if (br_is_serialize_error(cerr)) {
                        need_object_preview = true;
                    } else {
                        eval_ok = false;
                        eval_err = g_steal_pointer(&cerr);
                    }
                } else if (res && JSON_NODE_HOLDS_OBJECT(res)) {
                    JsonObject *ro2 = json_node_get_object(res);
                    if (json_object_has_member(ro2, "exceptionDetails") &&
                        JSON_NODE_HOLDS_OBJECT(json_object_get_member(ro2, "exceptionDetails"))) {
                        eval_ok = false;
                        eval_err = br_format_exception_details(
                            json_object_get_object_member(ro2, "exceptionDetails"));
                    }
                }
            } else {
                eval_ok = false;
                eval_err = g_steal_pointer(&ex);
            }
        }
    }

    // If result failed to serialize (circular / DOM node), re-run with returnByValue:false
    if (need_object_preview) {
        if (res) {
            json_node_free(res);
            res = NULL;
        }
        g_autofree char *params = br_build_eval_params(active_expr, false, repl_mode);
        g_autofree char *cerr = NULL;
        if (!br_cdp_call(bs, tc, "Runtime.evaluate", params, timeout_ms, &res, &cerr)) {
            eval_ok = false;
            eval_err = g_steal_pointer(&cerr);
        } else if (res && JSON_NODE_HOLDS_OBJECT(res)) {
            JsonObject *ro = json_node_get_object(res);
            if (json_object_has_member(ro, "exceptionDetails") &&
                JSON_NODE_HOLDS_OBJECT(json_object_get_member(ro, "exceptionDetails"))) {
                eval_ok = false;
                eval_err = br_format_exception_details(
                    json_object_get_object_member(ro, "exceptionDetails"));
            }
        }
    }

    g_autofree char *val_str = NULL;
    bool is_undefined = false;
    if (eval_ok && res && JSON_NODE_HOLDS_OBJECT(res)) {
        JsonObject *ro = json_node_get_object(res);
        if (json_object_has_member(ro, "result") &&
            JSON_NODE_HOLDS_OBJECT(json_object_get_member(ro, "result"))) {
            JsonObject *rv = json_object_get_object_member(ro, "result");
            if (need_object_preview && json_object_has_member(rv, "objectId")) {
                val_str = br_preview_remote_object(bs, tc, rv, timeout_ms);
            } else if (json_object_has_member(rv, "value")) {
                JsonNode *vn = json_object_get_member(rv, "value");
                if (vn && JSON_NODE_HOLDS_VALUE(vn) &&
                    json_node_get_value_type(vn) == G_TYPE_STRING) {
                    val_str = g_strdup(json_node_get_string(vn));
                } else {
                    val_str = br_json_to_str(vn);
                }
            } else {
                const char *desc = br_jstr(rv, "description");
                const char *t = br_jstr(rv, "type");
                if ((!desc || !*desc) && t && g_str_equal(t, "undefined")) {
                    is_undefined = true;
                    val_str = g_strdup("undefined");
                } else if (json_object_has_member(rv, "objectId")) {
                    val_str = br_preview_remote_object(bs, tc, rv, timeout_ms);
                } else {
                    val_str = g_strdup(desc ? desc : (t ? t : "undefined"));
                }
            }
        }
    }
    if (res) {
        json_node_free(res);
    }

    br_pump_events(bs, tc, 30, false);
    br_drain_events(bs, tc);

    g_autoptr(GString) console_out = g_string_new(NULL);
    guint64 delta = bs->console_seq >= seq_before ? (bs->console_seq - seq_before) : 0;
    if (delta > 0 && bs->console_logs && bs->console_logs->len > 0) {
        guint count = (guint)MIN(delta, (guint64)bs->console_logs->len);
        guint start = bs->console_logs->len - count;
        for (guint i = start; i < bs->console_logs->len; i++) {
            g_string_append_printf(console_out, "%s%s", console_out->len ? "\n" : "",
                                   (const char *)bs->console_logs->pdata[i]);
        }
    }

    if (!eval_ok) {
        if (err_out) {
            if (console_out->len > 0) {
                *err_out = g_strdup_printf("%s\n%s", console_out->str,
                                           eval_err ? eval_err : "JS exception");
            } else {
                *err_out = g_strdup(eval_err ? eval_err : "JS exception");
            }
        }
        return false;
    }

    if (out_val) {
        if (console_out->len > 0) {
            if (is_undefined) {
                *out_val = g_strdup(console_out->str);
            } else {
                *out_val = g_strdup_printf("%s\n=> %s", console_out->str,
                                           val_str ? val_str : "undefined");
            }
        } else {
            *out_val = g_strdup(val_str ? val_str : "undefined");
        }
    }
    return true;
}

static char *br_selector_js_expr(const char *target) {
    const char *t = target ? target : "";
    bool is_ref = false;
    const char *digits = t;
    if ((t[0] == '@' || t[0] == '#') && g_ascii_isdigit((guchar)t[1])) {
        digits = t + 1;
    }
    if (*digits) {
        is_ref = true;
        for (const char *p = digits; *p; p++) {
            if (!g_ascii_isdigit((guchar)*p)) {
                is_ref = false;
                break;
            }
        }
    }
    if (is_ref) {
        return g_strdup_printf("[data-colo-ref=\"%s\"]", digits);
    }
    return g_strdup(t);
}

static void br_wait_raf(BrowserSession *bs, const ToolContext *tc) {
    if (!bs || !bs->ws_open || br_cancelled(tc) || br_yielded(tc)) {
        return;
    }
    const char *js =
        "new Promise(r => {"
        "  const t = setTimeout(r, 400);"
        "  requestAnimationFrame(() => requestAnimationFrame(() => { clearTimeout(t); r(true); }));"
        "})";
    br_eval_js(bs, tc, js, 1000, NULL, NULL);
}

typedef struct {
    bool settled;
    bool yielded;
    bool cancelled;
    bool load_incomplete;
    bool fonts_pending;
    guint pending_net;
    guint pending_images;
    gint64 elapsed_ms;
    char ready_state[24];
} BrowserSettleInfo;

static char *br_format_settle_warning(const BrowserSettleInfo *si) {
    if (!si || si->settled) {
        return NULL;
    }
    if (si->cancelled) {
        return g_strdup("cancelled");
    }
    if (si->yielded) {
        return g_strdup("yielded early");
    }
    GPtrArray *parts = g_ptr_array_new_with_free_func(g_free);
    if (si->load_incomplete) {
        g_ptr_array_add(parts, g_strdup_printf("readyState=%s",
                                                 si->ready_state[0] ? si->ready_state : "loading"));
    }
    if (si->pending_net == 1) {
        g_ptr_array_add(parts, g_strdup("1 pending request"));
    } else if (si->pending_net > 1) {
        g_ptr_array_add(parts, g_strdup_printf("%u pending requests", si->pending_net));
    }
    if (si->pending_images == 1) {
        g_ptr_array_add(parts, g_strdup("1 pending image"));
    } else if (si->pending_images > 1) {
        g_ptr_array_add(parts, g_strdup_printf("%u pending images", si->pending_images));
    }
    if (si->fonts_pending) {
        g_ptr_array_add(parts, g_strdup("fonts loading"));
    }
    if (parts->len == 0) {
        g_ptr_array_free(parts, TRUE);
        return g_strdup("timed out");
    }
    g_ptr_array_add(parts, NULL);
    char *joined = g_strjoinv(", ", (char **)parts->pdata);
    g_ptr_array_free(parts, TRUE);
    return joined;
}

static void br_wait_net_idle_loop(BrowserSession *bs, const ToolContext *tc, gint64 deadline_us,
                                  int quiet_ms) {
    while (bs->ws_open && !br_cancelled(tc) && !br_yielded(tc)) {
        br_prune_stale_reqs(bs, 25 * G_USEC_PER_SEC);
        gint64 now = g_get_monotonic_time();
        guint inflight = bs->inflight_reqs ? g_hash_table_size(bs->inflight_reqs) : 0;
        bool quiet_ok = (quiet_ms <= 0 || bs->last_net_activity_us == 0 ||
                         (now - bs->last_net_activity_us) >= (gint64)quiet_ms * 1000);
        if (!bs->page_loading && inflight == 0 && quiet_ok) {
            break;
        }
        if (now >= deadline_us) {
            break;
        }
        int slice_ms = (int)CLAMP((deadline_us - now) / 1000, 10, 50);
        br_pump_events(bs, tc, slice_ms, false);
    }
}

static void br_wait_settled(BrowserSession *bs, const ToolContext *tc, int timeout_ms, int quiet_ms,
                            BrowserSettleInfo *out) {
    BrowserSettleInfo local = {0};
    BrowserSettleInfo *si = out ? out : &local;
    memset(si, 0, sizeof *si);
    if (!bs || !bs->ws_open) {
        si->settled = true;
        return;
    }

    gint64 t0 = g_get_monotonic_time();
    int budget_ms = MAX(100, timeout_ms);
    gint64 deadline = t0 + (gint64)budget_ms * 1000;
    gint64 net_deadline = (budget_ms >= 3000) ? (deadline - 1500 * 1000) : deadline;

    // Phase 1: load + network idle (excluding SSE/WebSocket/Ping/data:)
    br_drain_events(bs, tc);
    br_wait_net_idle_loop(bs, tc, net_deadline, quiet_ms);

    if (br_cancelled(tc)) {
        si->cancelled = true;
    } else if (br_yielded(tc)) {
        si->yielded = true;
    }

    // Phase 2: in-page readyState, fonts.ready, visible non-lazy images load+decode, 2x rAF
    if (bs->ws_open && !si->cancelled && !si->yielded) {
        gint64 rem_ms = (deadline - g_get_monotonic_time()) / 1000;
        int js_budget = (int)CLAMP(rem_ms, 500, 8000);
        g_autofree char *js = g_strdup_printf(
            "(async () => {"
            "  const budget = %d, start = performance.now();"
            "  const rem = () => Math.max(0, budget - (performance.now() - start));"
            "  const race = (p, ms) => Promise.race([p, new Promise(r => setTimeout(r, Math.max(0, ms)))]);"
            "  if (document.readyState !== 'complete' && rem() > 0) {"
            "    await race(new Promise(r => {"
            "      if (document.readyState === 'complete') r();"
            "      else window.addEventListener('load', r, {once:true});"
            "    }), rem());"
            "  }"
            "  let fontsReady = true;"
            "  if (document.fonts && document.fonts.status !== 'loaded' && rem() > 0) {"
            "    await race(document.fonts.ready.catch(() => {}), Math.min(rem(), 3000));"
            "    fontsReady = (document.fonts.status === 'loaded');"
            "  }"
            "  const vh = window.innerHeight || 800;"
            "  const needImg = (img) => {"
            "    if (!img || !(img.currentSrc || img.getAttribute('src') || img.getAttribute('srcset'))) return false;"
            "    const r = img.getBoundingClientRect(), st = getComputedStyle(img);"
            "    if (st.display === 'none' || st.visibility === 'hidden' || Number(st.opacity) === 0) return false;"
            "    if (img.loading === 'lazy' && (r.bottom < -100 || r.top > vh + 200)) return false;"
            "    return true;"
            "  };"
            "  const imgs = Array.from(document.images || []).filter(needImg);"
            "  const loading = imgs.filter(i => !i.complete);"
            "  if (loading.length > 0 && rem() > 0) {"
            "    await race(Promise.all(loading.map(i => new Promise(r => {"
            "      i.addEventListener('load', r, {once:true});"
            "      i.addEventListener('error', r, {once:true});"
            "    }))), Math.min(rem(), 4000));"
            "  }"
            "  const dec = imgs.filter(i => i.complete && i.naturalWidth > 0 && typeof i.decode === 'function');"
            "  if (dec.length > 0 && rem() > 0) {"
            "    await race(Promise.all(dec.map(i => i.decode().catch(() => {}))), Math.min(rem(), 1500));"
            "  }"
            "  const pendingImages = Array.from(document.images || []).filter(i => needImg(i) && !i.complete).length;"
            "  if (rem() > 0) {"
            "    await race(new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r))), Math.min(rem(), 500));"
            "  }"
            "  return JSON.stringify({readyState: document.readyState, fontsReady, pendingImages});"
            "})()",
            js_budget);
        g_autofree char *res_str = NULL;
        if (br_eval_js(bs, tc, js, js_budget + 1000, &res_str, NULL) && res_str && *res_str) {
            g_autoptr(JsonParser) p = json_parser_new();
            if (json_parser_load_from_data(p, res_str, -1, NULL)) {
                JsonNode *root = json_parser_get_root(p);
                if (root && JSON_NODE_HOLDS_OBJECT(root)) {
                    JsonObject *ro = json_node_get_object(root);
                    const char *rs = br_jstr(ro, "readyState");
                    if (rs && *rs) {
                        g_strlcpy(si->ready_state, rs, sizeof si->ready_state);
                        if (!g_str_equal(rs, "complete")) {
                            si->load_incomplete = true;
                        }
                    }
                    if (json_object_has_member(ro, "fontsReady") &&
                        !json_object_get_null_member(ro, "fontsReady")) {
                        JsonNode *fn = json_object_get_member(ro, "fontsReady");
                        if (JSON_NODE_HOLDS_VALUE(fn) &&
                            json_node_get_value_type(fn) == G_TYPE_BOOLEAN &&
                            !json_node_get_boolean(fn)) {
                            si->fonts_pending = true;
                        }
                    }
                    if (json_object_has_member(ro, "pendingImages") &&
                        !json_object_get_null_member(ro, "pendingImages")) {
                        gint64 pi = json_object_get_int_member(ro, "pendingImages");
                        if (pi > 0) {
                            si->pending_images = (guint)pi;
                        }
                    }
                }
            }
        }
    }

    // Follow-up drain & bounded retry if Phase 2 triggered new requests
    br_drain_events(bs, tc);
    br_prune_stale_reqs(bs, 25 * G_USEC_PER_SEC);
    guint inflight = bs->inflight_reqs ? g_hash_table_size(bs->inflight_reqs) : 0;
    if (!si->cancelled && !si->yielded && bs->ws_open && inflight > 0) {
        gint64 now = g_get_monotonic_time();
        if (deadline - now > 400 * 1000) {
            br_wait_net_idle_loop(bs, tc, deadline, MIN(quiet_ms, 200));
            br_wait_raf(bs, tc);
            br_drain_events(bs, tc);
            br_prune_stale_reqs(bs, 25 * G_USEC_PER_SEC);
        }
    }

    if (br_cancelled(tc)) {
        si->cancelled = true;
    } else if (br_yielded(tc)) {
        si->yielded = true;
    }
    si->pending_net = bs->inflight_reqs ? g_hash_table_size(bs->inflight_reqs) : 0;
    if (bs->page_loading && !si->load_incomplete) {
        si->load_incomplete = true;
        if (!si->ready_state[0]) {
            g_strlcpy(si->ready_state, "loading", sizeof si->ready_state);
        }
    }
    si->elapsed_ms = (g_get_monotonic_time() - t0) / 1000;
    si->settled = !si->cancelled && !si->yielded && !si->load_incomplete && !si->fonts_pending &&
                  si->pending_net == 0 && si->pending_images == 0;
}

typedef enum {
    BR_WAIT_SELECTOR,
    BR_WAIT_GONE,
    BR_WAIT_TEXT,
    BR_WAIT_JS,
} BrWaitMode;

static bool br_wait_condition(BrowserSession *bs, const ToolContext *tc, BrWaitMode mode,
                              const char *arg, int timeout_ms, bool *yielded_out,
                              char **err_out) {
    if (yielded_out) {
        *yielded_out = false;
    }
    if (!bs || !bs->ws_open) {
        if (err_out) *err_out = g_strdup("browser session not connected");
        return false;
    }
    g_autofree char *js = NULL;
    if (mode == BR_WAIT_SELECTOR) {
        g_autofree char *sel = br_selector_js_expr(arg);
        g_autofree char *qsel = br_json_escape_str(sel);
        js = g_strdup_printf(
            "(() => {"
            "  const el = document.querySelector(%s);"
            "  if (!el) return false;"
            "  const r = el.getBoundingClientRect(), st = getComputedStyle(el);"
            "  return r.width > 0 && r.height > 0 && st.visibility !== 'hidden' && st.display !== 'none';"
            "})()",
            qsel);
    } else if (mode == BR_WAIT_GONE) {
        g_autofree char *sel = br_selector_js_expr(arg);
        g_autofree char *qsel = br_json_escape_str(sel);
        js = g_strdup_printf(
            "(() => {"
            "  const els = document.querySelectorAll(%s);"
            "  for (const el of els) {"
            "    const r = el.getBoundingClientRect(), st = getComputedStyle(el);"
            "    if (r.width > 0 && r.height > 0 && st.visibility !== 'hidden' && st.display !== 'none') return false;"
            "  }"
            "  return true;"
            "})()",
            qsel);
    } else if (mode == BR_WAIT_TEXT) {
        g_autofree char *qtxt = br_json_escape_str(arg);
        js = g_strdup_printf(
            "(() => ((document.body && document.body.innerText) || '').includes(%s))()", qtxt);
    } else {
        js = g_strdup_printf(
            "(async () => { try { return Boolean(await (%s)); } catch (e) { return false; } })()",
            arg ? arg : "false");
    }

    gint64 deadline = g_get_monotonic_time() + (gint64)MAX(50, timeout_ms) * 1000;
    for (;;) {
        if (br_cancelled(tc)) {
            if (err_out) *err_out = g_strdup("cancelled");
            return false;
        }
        if (br_yielded(tc)) {
            if (yielded_out) *yielded_out = true;
            return false;
        }
        g_autofree char *val = NULL;
        g_autofree char *eval_err = NULL;
        if (br_eval_js(bs, tc, js, 5000, &val, &eval_err) && val && g_str_equal(val, "true")) {
            return true;
        }
        if (!bs->ws_open) {
            if (err_out) *err_out = eval_err ? g_steal_pointer(&eval_err) : g_strdup("browser WebSocket closed");
            return false;
        }
        gint64 now = g_get_monotonic_time();
        if (now >= deadline) {
            if (err_out) *err_out = g_strdup("timed out");
            return false;
        }
        int step_ms = (int)CLAMP((deadline - now) / 1000, 10, 100);
        br_pump_events(bs, tc, step_ms, false);
    }
}

static char *br_take_snapshot(BrowserSession *bs, const ToolContext *tc, int max_els) {
    g_autofree char *js = g_strdup_printf(
        "(() => {"
        "  const max = %d;"
        "  document.querySelectorAll('[data-colo-ref]').forEach(el => el.removeAttribute('data-colo-ref'));"
        "  const sel = 'a[href],button,input,select,textarea,[role=\"button\"],[role=\"link\"],[tabindex]:not([tabindex=\"-1\"])';"
        "  const items = [];"
        "  let ref = 0;"
        "  for (const el of document.querySelectorAll(sel)) {"
        "    if (ref >= max) break;"
        "    const r = el.getBoundingClientRect();"
        "    const st = getComputedStyle(el);"
        "    if (r.width === 0 || r.height === 0 || st.visibility === 'hidden' || st.display === 'none') continue;"
        "    ref++;"
        "    el.setAttribute('data-colo-ref', String(ref));"
        "    const tag = el.tagName.toLowerCase();"
        "    const txt = (el.innerText || el.value || el.getAttribute('aria-label') || el.getAttribute('placeholder') || el.title || '').replace(/\\s+/g,' ').trim().slice(0,80);"
        "    const id = el.id ? (' #' + el.id) : '';"
        "    const tp = el.type ? (' type=' + el.type) : '';"
        "    items.push(`[${ref}] ${tag}${tp}${id} \"${txt}\"`);"
        "  }"
        "  const bodyText = (document.body && document.body.innerText || '').replace(/\\n{3,}/g,'\\n\\n').trim().slice(0,2000);"
        "  return JSON.stringify({"
        "    url: location.href, title: document.title,"
        "    vw: window.innerWidth, vh: window.innerHeight,"
        "    sw: document.documentElement.scrollWidth, sh: document.documentElement.scrollHeight,"
        "    elements: items, text: bodyText"
        "  });"
        "})()",
        CLAMP(max_els, 10, 200));
    g_autofree char *json = NULL;
    g_autofree char *err = NULL;
    if (!br_eval_js(bs, tc, js, 10000, &json, &err) || !json) {
        return g_strdup_printf("snapshot failed: %s", err ? err : "unknown");
    }
    g_autoptr(JsonParser) p = json_parser_new();
    if (!json_parser_load_from_data(p, json, -1, NULL)) {
        return g_steal_pointer(&json);
    }
    JsonNode *root = json_parser_get_root(p);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        return g_strdup("snapshot failed: unexpected page payload");
    }
    JsonObject *o = json_node_get_object(root);
    GString *out = g_string_new(NULL);
    g_string_append_printf(out, "url: %s\ntitle: %s\nviewport: %dx%d (page %dx%d)",
                           br_jstr(o, "url") ? br_jstr(o, "url") : "",
                           br_jstr(o, "title") ? br_jstr(o, "title") : "",
                           json_object_has_member(o, "vw") ? (int)json_object_get_int_member(o, "vw") : 0,
                           json_object_has_member(o, "vh") ? (int)json_object_get_int_member(o, "vh") : 0,
                           json_object_has_member(o, "sw") ? (int)json_object_get_int_member(o, "sw") : 0,
                           json_object_has_member(o, "sh") ? (int)json_object_get_int_member(o, "sh") : 0);
    g_string_append_printf(out, "\nconsole/net logs: %u console, %u net-errors",
                           bs->console_logs->len, bs->network_errors->len);
    if (json_object_has_member(o, "elements") &&
        JSON_NODE_HOLDS_ARRAY(json_object_get_member(o, "elements"))) {
        JsonArray *els = json_object_get_array_member(o, "elements");
        guint n = json_array_get_length(els);
        g_string_append_printf(out, "\ninteractive (%u):", n);
        for (guint i = 0; i < n; i++) {
            const char *it = json_array_get_string_element(els, i);
            if (it) {
                g_string_append_printf(out, "\n  %s", it);
            }
        }
    }
    const char *txt = br_jstr(o, "text");
    if (txt && *txt) {
        g_string_append_printf(out, "\nvisible text:\n%s", txt);
    }
    return g_string_free(out, false);
}

static bool br_dispatch_key(BrowserSession *bs, const ToolContext *tc, const char *key_name,
                            char **err_out) {
    const char *k = key_name ? key_name : "Enter";
    int vk = 0;
    const char *text = NULL;
    if (g_ascii_strcasecmp(k, "Enter") == 0) {
        k = "Enter";
        vk = 13;
        text = "\r";
    } else if (g_ascii_strcasecmp(k, "Escape") == 0 || g_ascii_strcasecmp(k, "Esc") == 0) {
        k = "Escape";
        vk = 27;
    } else if (g_ascii_strcasecmp(k, "Tab") == 0) {
        k = "Tab";
        vk = 9;
    } else if (g_ascii_strcasecmp(k, "Backspace") == 0) {
        k = "Backspace";
        vk = 8;
    } else if (g_ascii_strcasecmp(k, "Space") == 0 || g_str_equal(k, " ")) {
        k = " ";
        vk = 32;
        text = " ";
    } else if (g_ascii_strcasecmp(k, "ArrowDown") == 0) {
        k = "ArrowDown";
        vk = 40;
    } else if (g_ascii_strcasecmp(k, "ArrowUp") == 0) {
        k = "ArrowUp";
        vk = 38;
    } else if (g_ascii_strcasecmp(k, "ArrowLeft") == 0) {
        k = "ArrowLeft";
        vk = 37;
    } else if (g_ascii_strcasecmp(k, "ArrowRight") == 0) {
        k = "ArrowRight";
        vk = 39;
    } else if (strlen(k) == 1) {
        vk = (int)g_ascii_toupper(k[0]);
        text = k;
    }
    g_autofree char *qk = br_json_escape_str(k);
    g_autofree char *qt = text ? br_json_escape_str(text) : NULL;
    g_autofree char *down =
        qt ? g_strdup_printf(
                 "{\"type\":\"keyDown\",\"key\":%s,\"text\":%s,\"windowsVirtualKeyCode\":%d}", qk,
                 qt, vk)
           : g_strdup_printf("{\"type\":\"keyDown\",\"key\":%s,\"windowsVirtualKeyCode\":%d}", qk,
                             vk);
    g_autofree char *up =
        g_strdup_printf("{\"type\":\"keyUp\",\"key\":%s,\"windowsVirtualKeyCode\":%d}", qk, vk);
    if (!br_cdp_call(bs, tc, "Input.dispatchKeyEvent", down, 5000, NULL, err_out)) {
        return false;
    }
    return br_cdp_call(bs, tc, "Input.dispatchKeyEvent", up, 5000, NULL, err_out);
}

// ---------- Public Command Dispatcher ----------

char *browser_execute_command(ToolContext *tc, const char *argument, const char *body,
                              const char **kind) {
    *kind = "err";
    if (!tc) {
        return g_strdup("browser: missing tool context");
    }
    g_autoptr(GPtrArray) toks = tools_tokenize(argument ? argument : "");
    if (!toks || toks->len == 0) {
        return g_strdup(
            "browser usage: &browser open <url> [w=1280] [h=800] [wait=<ms>] [timeout=15000] "
            "[selector=<css>] [mobile] | shot [full] [selector=<css>] [wait=<ms>] [timeout=8000] "
            "[nowait] [detail=low|high] [save=<path>] | wait [selector=<css>] [gone=<css>] "
            "[text=<str>] [idle] [ms=<N>|<N>] [timeout=10000] [quiet=300] | snapshot [max=80] "
            "[nowait] | click <ref|css> | type <ref|css> [clear] [enter] | key <name> | "
            "scroll <dir|px> | resize <w> <h> [mobile] | eval | console [clear] | status | close");
    }
    const char *sub = toks->pdata[0];

    if (g_ascii_strcasecmp(sub, "close") == 0) {
        if (tc->browser) {
            browser_session_free(tc->browser);
            tc->browser = NULL;
        }
        *kind = "out";
        return g_strdup("browser closed");
    }

    if (g_ascii_strcasecmp(sub, "status") == 0) {
        g_autofree char *exe = browser_find_executable();
        BrowserSession *bs = tc->browser;
        *kind = "out";
        if (!bs || !bs->ws_open) {
            return g_strdup_printf("browser status: idle (detected=%s)",
                                   exe ? exe : "none — install Edge/Chrome/Chromium");
        }
        br_drain_events(bs, tc);
        br_prune_stale_reqs(bs, 25 * G_USEC_PER_SEC);
        guint inflight = bs->inflight_reqs ? g_hash_table_size(bs->inflight_reqs) : 0;
        return g_strdup_printf(
            "browser status: running (exe=%s, url=%s, viewport=%dx%d%s, loading=%s, inflight=%u, "
            "console=%u, net_errors=%u)",
            bs->exe_path ? bs->exe_path : (exe ? exe : "attached"),
            bs->current_url ? bs->current_url : "about:blank", bs->width, bs->height,
            bs->mobile ? " mobile" : "", bs->page_loading ? "yes" : "no", inflight,
            bs->console_logs->len, bs->network_errors->len);
    }

    g_autofree char *err = NULL;
    if (!br_ensure_launched(tc, &err)) {
        return g_strdup_printf("browser %s: %s", sub, err ? err : "failed to launch browser");
    }
    BrowserSession *bs = tc->browser;

    if (g_ascii_strcasecmp(sub, "open") == 0) {
        if (toks->len < 2) {
            return g_strdup(
                "browser open: usage: &browser open <url> [w=1280] [h=800] [wait=<ms>] "
                "[timeout=15000] [selector=<css>] [mobile]");
        }
        const char *url = toks->pdata[1];
        const char *selector = NULL;
        int extra_wait_ms = 0;
        bool has_wait = false;
        int timeout_ms = 15000;
        bool resized = false;
        for (guint i = 2; i < toks->len; i++) {
            const char *t = toks->pdata[i];
            if (g_str_has_prefix(t, "w=")) {
                bs->width = CLAMP(atoi(t + 2), 240, 4096);
                resized = true;
            } else if (g_str_has_prefix(t, "h=")) {
                bs->height = CLAMP(atoi(t + 2), 240, 4096);
                resized = true;
            } else if (g_str_has_prefix(t, "wait=")) {
                extra_wait_ms = CLAMP(atoi(t + 5), 0, 10000);
                has_wait = true;
            } else if (g_str_has_prefix(t, "timeout=")) {
                timeout_ms = CLAMP(atoi(t + 8), 500, 60000);
            } else if (g_str_has_prefix(t, "selector=")) {
                selector = t + 9;
            } else if (g_str_equal(t, "mobile")) {
                bs->mobile = true;
                resized = true;
            }
        }
        if (resized) {
            g_autofree char *vp = g_strdup_printf(
                "{\"width\":%d,\"height\":%d,\"deviceScaleFactor\":%d,\"mobile\":%s}", bs->width,
                bs->height, bs->mobile ? 2 : 1, bs->mobile ? "true" : "false");
            br_cdp_call(bs, tc, "Emulation.setDeviceMetricsOverride", vp, 10000, NULL, NULL);
        }
        if (bs->inflight_reqs) {
            g_hash_table_remove_all(bs->inflight_reqs);
        }
        if (!browser_urls_same_document(bs->current_url, url)) {
            br_clear_page_logs(bs);
        }
        bs->load_fired = false;
        bs->page_loading = false;
        bs->last_net_activity_us = g_get_monotonic_time();
        g_autofree char *qurl = br_json_escape_str(url);
        g_autofree char *params = g_strdup_printf("{\"url\":%s}", qurl);
        JsonNode *res = NULL;
        if (!br_cdp_call(bs, tc, "Page.navigate", params, 20000, &res, &err)) {
            if (res) json_node_free(res);
            return g_strdup_printf("browser open: %s", err ? err : "navigation failed");
        }
        if (res && JSON_NODE_HOLDS_OBJECT(res)) {
            JsonObject *ro = json_node_get_object(res);
            const char *nav_err = br_jstr(ro, "errorText");
            if (nav_err && *nav_err) {
                g_autofree char *ne = g_strdup(nav_err);
                json_node_free(res);
                return g_strdup_printf("browser open: navigation failed: %s", ne);
            }
            const char *fid = br_jstr(ro, "frameId");
            if (fid && *fid) {
                g_free(bs->main_frame_id);
                bs->main_frame_id = g_strdup(fid);
            }
            const char *lid = br_jstr(ro, "loaderId");
            if (lid && *lid) {
                if (!bs->load_fired) {
                    bs->page_loading = true;
                }
            } else if (fid && *fid) {
                // Same-document (hash/fragment) navigation
                bs->page_loading = false;
                bs->load_fired = true;
            }
        }
        if (res) json_node_free(res);
        g_free(bs->current_url);
        bs->current_url = g_strdup(url);

        gint64 open_t0 = g_get_monotonic_time();
        BrowserSettleInfo si = {0};
        br_wait_settled(bs, tc, timeout_ms, (has_wait && extra_wait_ms == 0) ? 0 : 300, &si);
        if (has_wait && extra_wait_ms > 0 && !br_cancelled(tc) && !br_yielded(tc)) {
            br_pump_events(bs, tc, extra_wait_ms, false);
            br_drain_events(bs, tc);
            br_prune_stale_reqs(bs, 25 * G_USEC_PER_SEC);
            guint inflight = bs->inflight_reqs ? g_hash_table_size(bs->inflight_reqs) : 0;
            if (bs->page_loading || inflight > 0) {
                br_wait_settled(bs, tc, MIN(timeout_ms, 5000), 200, &si);
            }
        }
        g_autofree char *warn = br_format_settle_warning(&si);
        if (selector && *selector && !br_cancelled(tc) && !br_yielded(tc)) {
            gint64 used_ms = (g_get_monotonic_time() - open_t0) / 1000;
            int rem_ms = (int)MAX(500, timeout_ms - used_ms);
            bool yld = false;
            g_autofree char *serr = NULL;
            if (br_wait_condition(bs, tc, BR_WAIT_SELECTOR, selector, rem_ms, &yld, &serr)) {
                br_wait_raf(bs, tc);
            } else if (!yld) {
                g_autofree char *smsg = g_strdup_printf("selector '%s' not visible", selector);
                char *combined = warn ? g_strdup_printf("%s, %s", warn, smsg) : g_strdup(smsg);
                g_free(warn);
                warn = combined;
            } else if (!warn) {
                warn = g_strdup("yielded early");
            }
        }
        gint64 total_ms = (g_get_monotonic_time() - open_t0) / 1000;
        g_autofree char *ready_line = warn ? g_strdup_printf("ready: partial (%s)", warn)
                                           : g_strdup_printf("ready: settled (%" G_GINT64_FORMAT "ms)",
                                                             total_ms);
        g_autofree char *snap = br_take_snapshot(bs, tc, 80);
        *kind = "out";
        g_autofree char *esc = tools_escape_sigils(snap);
        return g_strdup_printf("browser open %s\n%s\n%s", url, ready_line, esc);
    }

    if (g_ascii_strcasecmp(sub, "wait") == 0) {
        const char *selector = NULL;
        const char *gone = NULL;
        const char *text = NULL;
        int fixed_ms = -1;
        int timeout_ms = 10000;
        int quiet_ms = 300;
        bool want_idle = false;
        for (guint i = 1; i < toks->len; i++) {
            const char *t = toks->pdata[i];
            if (g_str_has_prefix(t, "selector=")) {
                selector = t + 9;
            } else if (g_str_has_prefix(t, "gone=")) {
                gone = t + 5;
            } else if (g_str_has_prefix(t, "text=")) {
                text = t + 5;
            } else if (g_str_has_prefix(t, "ms=")) {
                fixed_ms = CLAMP(atoi(t + 3), 0, 30000);
            } else if (g_str_has_prefix(t, "timeout=")) {
                timeout_ms = CLAMP(atoi(t + 8), 100, 60000);
            } else if (g_str_has_prefix(t, "quiet=")) {
                quiet_ms = CLAMP(atoi(t + 6), 0, 5000);
            } else if (g_ascii_strcasecmp(t, "idle") == 0) {
                want_idle = true;
            } else if (g_ascii_isdigit((guchar)t[0])) {
                fixed_ms = CLAMP(atoi(t), 0, 30000);
            }
        }
        gint64 wt0 = g_get_monotonic_time();
        if (fixed_ms >= 0 && !selector && !gone && !text && !want_idle && (!body || !*body)) {
            br_pump_events(bs, tc, fixed_ms, false);
            gint64 ems = (g_get_monotonic_time() - wt0) / 1000;
            if (br_cancelled(tc)) {
                return g_strdup("browser wait: cancelled");
            }
            *kind = "out";
            return g_strdup_printf("browser wait: %s (%" G_GINT64_FORMAT "ms)",
                                   br_yielded(tc) ? "yielded early" : "done", ems);
        }
        if (selector || gone || text || (!want_idle && body && *body)) {
            BrWaitMode mode = BR_WAIT_JS;
            const char *arg = body;
            const char *label = "js";
            if (selector) {
                mode = BR_WAIT_SELECTOR;
                arg = selector;
                label = selector;
            } else if (gone) {
                mode = BR_WAIT_GONE;
                arg = gone;
                label = gone;
            } else if (text) {
                mode = BR_WAIT_TEXT;
                arg = text;
                label = text;
            }
            bool yld = false;
            g_autofree char *werr = NULL;
            bool ok = br_wait_condition(bs, tc, mode, arg, timeout_ms, &yld, &werr);
            gint64 ems = (g_get_monotonic_time() - wt0) / 1000;
            if (ok) {
                br_wait_raf(bs, tc);
                *kind = "out";
                return g_strdup_printf("browser wait: matched %s (%" G_GINT64_FORMAT "ms)", label,
                                       ems);
            }
            if (yld) {
                *kind = "out";
                return g_strdup_printf("browser wait: yielded early waiting for %s (%" G_GINT64_FORMAT "ms)",
                                       label, ems);
            }
            return g_strdup_printf("browser wait: %s waiting for %s (%" G_GINT64_FORMAT "ms)",
                                   werr ? werr : "timed out", label, ems);
        }
        // Default: wait idle
        BrowserSettleInfo si = {0};
        br_wait_settled(bs, tc, timeout_ms, quiet_ms, &si);
        if (si.cancelled) {
            return g_strdup("browser wait: cancelled");
        }
        *kind = "out";
        if (si.settled) {
            return g_strdup_printf("browser wait: idle (settled in %" G_GINT64_FORMAT "ms)",
                                   si.elapsed_ms);
        }
        g_autofree char *warn = br_format_settle_warning(&si);
        return g_strdup_printf("browser wait: partial (%s, %" G_GINT64_FORMAT "ms)",
                               warn ? warn : "timed out", si.elapsed_ms);
    }

    if (g_ascii_strcasecmp(sub, "snapshot") == 0) {
        int max_els = 80;
        bool nowait = false;
        for (guint i = 1; i < toks->len; i++) {
            const char *t = toks->pdata[i];
            if (g_str_has_prefix(t, "max=")) {
                max_els = atoi(t + 4);
            } else if (g_str_equal(t, "nowait")) {
                nowait = true;
            }
        }
        if (!nowait) {
            br_drain_events(bs, tc);
            br_prune_stale_reqs(bs, 25 * G_USEC_PER_SEC);
            guint inflight = bs->inflight_reqs ? g_hash_table_size(bs->inflight_reqs) : 0;
            if (bs->page_loading || inflight > 0) {
                br_wait_settled(bs, tc, 5000, 200, NULL);
            }
        }
        g_autofree char *snap = br_take_snapshot(bs, tc, max_els);
        *kind = "out";
        g_autofree char *esc = tools_escape_sigils(snap);
        return g_strdup_printf("browser snapshot\n%s", esc);
    }

    if (g_ascii_strcasecmp(sub, "shot") == 0 || g_ascii_strcasecmp(sub, "screenshot") == 0) {
        bool full = false;
        bool nowait = false;
        bool has_wait = false;
        int extra_wait_ms = 0;
        int timeout_ms = 8000;
        const char *selector = NULL;
        const char *detail = NULL;
        const char *save_path = NULL;
        for (guint i = 1; i < toks->len; i++) {
            const char *t = toks->pdata[i];
            if (g_str_equal(t, "full")) {
                full = true;
            } else if (g_str_equal(t, "nowait")) {
                nowait = true;
            } else if (g_str_has_prefix(t, "wait=")) {
                extra_wait_ms = CLAMP(atoi(t + 5), 0, 10000);
                has_wait = true;
            } else if (g_str_has_prefix(t, "timeout=")) {
                timeout_ms = CLAMP(atoi(t + 8), 200, 60000);
            } else if (g_str_has_prefix(t, "selector=")) {
                selector = t + 9;
            } else if (g_str_has_prefix(t, "detail=")) {
                detail = t + 7;
            } else if (g_str_has_prefix(t, "save=")) {
                save_path = t + 5;
            }
        }
        BrowserSettleInfo si = {.settled = true};
        if (!nowait) {
            br_wait_settled(bs, tc, timeout_ms, 250, &si);
            if (has_wait && extra_wait_ms > 0 && !br_cancelled(tc) && !br_yielded(tc)) {
                br_pump_events(bs, tc, extra_wait_ms, false);
                br_drain_events(bs, tc);
                br_prune_stale_reqs(bs, 25 * G_USEC_PER_SEC);
                guint inflight = bs->inflight_reqs ? g_hash_table_size(bs->inflight_reqs) : 0;
                if (bs->page_loading || inflight > 0) {
                    br_wait_settled(bs, tc, MIN(timeout_ms, 3000), 150, &si);
                }
            }
        }
        if (br_cancelled(tc)) {
            return g_strdup("browser shot: cancelled");
        }
        g_autofree char *clip_json = NULL;
        if (selector && *selector) {
            if (!nowait && !br_yielded(tc)) {
                bool yld = false;
                br_wait_condition(bs, tc, BR_WAIT_SELECTOR, selector, timeout_ms, &yld, NULL);
            }
            g_autofree char *sel = br_selector_js_expr(selector);
            g_autofree char *qsel = br_json_escape_str(sel);
            g_autofree char *js = g_strdup_printf(
                "(async () => {"
                "  const el = document.querySelector(%s);"
                "  if (!el) return null;"
                "  el.scrollIntoView({block:'center',behavior:'instant'});"
                "  await new Promise(r => requestAnimationFrame(r));"
                "  const r = el.getBoundingClientRect();"
                "  return JSON.stringify({x:Math.max(0,r.left+window.scrollX),y:Math.max(0,r.top+window.scrollY),width:Math.max(1,r.width),height:Math.max(1,r.height),scale:1});"
                "})()",
                qsel);
            g_autofree char *cval = NULL;
            if (!br_eval_js(bs, tc, js, 10000, &cval, &err) || !cval || g_str_equal(cval, "null")) {
                return g_strdup_printf("browser shot: selector not found: %s", selector);
            }
            clip_json = g_steal_pointer(&cval);
        }
        GString *params = g_string_new("{\"format\":\"png\"");
        if (full || clip_json) {
            g_string_append(params, ",\"captureBeyondViewport\":true");
        }
        if (clip_json) {
            g_string_append_printf(params, ",\"clip\":%s", clip_json);
        }
        g_string_append_c(params, '}');
        JsonNode *res = NULL;
        bool ok = br_cdp_call(bs, tc, "Page.captureScreenshot", params->str, 20000, &res, &err);
        g_string_free(params, true);
        if (!ok || !res || !JSON_NODE_HOLDS_OBJECT(res)) {
            if (res) json_node_free(res);
            return g_strdup_printf("browser shot: %s", err ? err : "capture failed");
        }
        const char *b64 = br_jstr(json_node_get_object(res), "data");
        if (!b64 || !*b64) {
            json_node_free(res);
            return g_strdup("browser shot: empty screenshot payload");
        }
        gsize png_len = 0;
        guchar *png = g_base64_decode(b64, &png_len);
        json_node_free(res);
        if (!png || png_len == 0) {
            g_free(png);
            return g_strdup("browser shot: failed to decode PNG");
        }
        g_autofree char *out_path = NULL;
        if (save_path && *save_path) {
            if (tc->read_only) {
                g_free(png);
                return g_strdup("browser shot: save= denied for read-only subagent");
            }
            if (g_path_is_absolute(save_path)) {
                out_path = g_strdup(save_path);
            } else {
                out_path = g_build_filename(tc->root_path ? tc->root_path : ".", save_path, NULL);
            }
            g_autofree char *canon = g_canonicalize_filename(out_path, NULL);
            g_autofree char *norm = g_strdup(canon ? canon : out_path);
            for (char *p = norm; *p; p++) {
                if (*p == '\\') *p = '/';
            }
            bool leaf_is_link = false;
#ifdef _WIN32
            g_autofree gunichar2 *wout = g_utf8_to_utf16(norm, -1, NULL, NULL, NULL);
            if (wout) {
                DWORD attr = GetFileAttributesW((LPCWSTR)wout);
                leaf_is_link =
                    (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0);
            }
#else
            leaf_is_link = g_file_test(norm, G_FILE_TEST_IS_SYMLINK);
#endif
            // Resolve deepest existing ancestor realpath + remaining tail so symlinks cannot
            // bypass .git/.env/.colosseum/review_mode/owns_globs checks.
            g_autofree char *resolved = NULL;
            {
                g_autofree char *probe = g_strdup(norm);
                g_autofree char *tail = g_strdup("");
                for (int depth = 0; depth < 32; depth++) {
                    g_autofree char *rp_raw = NULL;
#ifdef _WIN32
                    g_autofree gunichar2 *wp = g_utf8_to_utf16(probe, -1, NULL, NULL, NULL);
                    if (wp) {
                        HANDLE h = CreateFileW((LPCWSTR)wp, 0,
                                               FILE_SHARE_READ | FILE_SHARE_WRITE |
                                                   FILE_SHARE_DELETE,
                                               NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS,
                                               NULL);
                        if (h != INVALID_HANDLE_VALUE) {
                            wchar_t rbuf[MAX_PATH * 4];
                            DWORD rn = GetFinalPathNameByHandleW(h, rbuf, (DWORD)G_N_ELEMENTS(rbuf),
                                                                 FILE_NAME_NORMALIZED);
                            CloseHandle(h);
                            if (rn > 0 && rn < G_N_ELEMENTS(rbuf)) {
                                const wchar_t *rp_p = rbuf;
                                if (wcsncmp(rp_p, L"\\\\?\\", 4) == 0 &&
                                    g_ascii_isalpha((char)rp_p[4]) && rp_p[5] == L':') {
                                    rp_p += 4;
                                }
                                rp_raw = g_utf16_to_utf8((const gunichar2 *)rp_p, -1, NULL, NULL,
                                                         NULL);
                            }
                        }
                    }
#else
                    char *rp = realpath(probe, NULL);
                    if (rp) {
                        rp_raw = g_strdup(rp);
                        free(rp);
                    }
#endif
                    if (rp_raw) {
                        for (char *p = rp_raw; *p; p++) {
                            if (*p == '\\') *p = '/';
                        }
                        resolved = *tail ? g_strconcat(rp_raw, "/", tail, NULL) : g_strdup(rp_raw);
                        break;
                    }
                    g_autofree char *parent = g_path_get_dirname(probe);
                    if (!parent || g_str_equal(parent, probe)) {
                        break;
                    }
                    g_autofree char *bname = g_path_get_basename(probe);
                    g_autofree char *new_tail =
                        *tail ? g_strconcat(bname, "/", tail, NULL) : g_strdup(bname);
                    g_free(tail);
                    tail = g_steal_pointer(&new_tail);
                    g_free(probe);
                    probe = g_steal_pointer(&parent);
                }
            }
            const char *chk_path = resolved ? resolved : norm;
            g_autofree char *root_c =
                g_canonicalize_filename(tc->root_path ? tc->root_path : ".", NULL);
            g_autofree char *root_n = g_strdup(root_c ? root_c : ".");
            for (char *p = root_n; *p; p++) {
                if (*p == '\\') *p = '/';
            }
            size_t rlen = strlen(root_n);
            const char *rel_norm =
                (rlen > 0 && g_ascii_strncasecmp(norm, root_n, rlen) == 0 && norm[rlen] == '/')
                    ? norm + rlen + 1
                    : norm;
            const char *rel_res = (rlen > 0 && g_ascii_strncasecmp(chk_path, root_n, rlen) == 0 &&
                                   chk_path[rlen] == '/')
                                      ? chk_path + rlen + 1
                                      : chk_path;

            bool blocked = leaf_is_link;
            bool in_col_tmp = true;
            bool in_col_sketch = true;
            const char *cands[2] = {norm, resolved};
            const char *cand_rels[2] = {rel_norm, rel_res};
            for (int ci = 0; ci < 2 && !blocked; ci++) {
                if (!cands[ci]) {
                    continue;
                }
                g_autofree char *low = g_ascii_strdown(cands[ci], -1);
                g_autofree char *base = g_path_get_basename(low);
                const char *col = strstr(low, "/.colosseum/");
                bool c_col_tmp = (col && g_str_has_prefix(col, "/.colosseum/tmp/"));
                bool c_col_sketch = (col && g_str_has_prefix(col, "/.colosseum/sketchpad/"));
                if (strstr(low, "/.git/") || g_str_has_suffix(low, "/.git") ||
                    g_str_equal(base, ".env") || g_str_has_prefix(base, ".env.") ||
                    (col && !c_col_tmp && !c_col_sketch) ||
                    g_str_has_suffix(low, "/.colosseum")) {
                    blocked = true;
                    break;
                }
                g_autofree char *low_rel = g_ascii_strdown(cand_rels[ci], -1);
                if (!g_str_has_prefix(low_rel, ".colosseum/tmp/")) {
                    in_col_tmp = false;
                }
                if (!g_str_has_prefix(low_rel, ".colosseum/sketchpad/")) {
                    in_col_sketch = false;
                }
            }
            g_autofree char *low = g_ascii_strdown(chk_path, -1);
            g_autofree char *tmp_canon = g_canonicalize_filename(g_get_tmp_dir(), NULL);
            g_autofree char *tmp_norm = g_strdup(tmp_canon ? tmp_canon : g_get_tmp_dir());
            for (char *p = tmp_norm; tmp_norm && *p; p++) {
                if (*p == '\\') *p = '/';
            }
            size_t tlen = strlen(tmp_norm);
            while (tlen > 1 && tmp_norm[tlen - 1] == '/') {
                tmp_norm[--tlen] = '\0';
            }
            g_autofree char *tmp_low = g_ascii_strdown(tmp_norm ? tmp_norm : "", -1);
            bool in_tmp = (*tmp_low && g_str_has_prefix(low, tmp_low) &&
                           (low[tlen] == '/' || low[tlen] == '\0'));
            if (!blocked && tc->review_mode && !in_tmp && !in_col_tmp) {
                blocked = true;
            }
            if (!blocked && tc->owns_globs && tc->owns_globs->len > 0 && !in_tmp && !in_col_tmp) {
                bool allowed_n = false;
                bool allowed_r = (resolved == NULL);
                for (guint gi = 0; gi < tc->owns_globs->len; gi++) {
                    const char *g = tc->owns_globs->pdata[gi];
                    if (tools_glob_match(g, rel_norm)) {
                        allowed_n = true;
                    }
                    if (resolved && tools_glob_match(g, rel_res)) {
                        allowed_r = true;
                    }
                }
                if (!allowed_n || !allowed_r) {
                    blocked = true;
                }
            }
            if (blocked) {
                g_free(png);
                return g_strdup("browser shot: save= denied by workspace policy");
            }
            if (in_col_tmp || in_col_sketch) {
                workspace_ensure_git_exclude(tc->root_path);
            }
            if (tc->on_before_mutate && !in_col_tmp && !in_col_sketch) {
                tc->on_before_mutate(norm, tc->mutate_userdata);
            }
            g_free(out_path);
            out_path = g_steal_pointer(&norm);
        } else {
            g_autofree char *run_dir = g_build_filename(g_get_tmp_dir(), "colosseum-run", NULL);
            g_mkdir_with_parents(run_dir, 0700);
            out_path = g_strdup_printf("%s%cbrowser-shot-%d-%d.png", run_dir, G_DIR_SEPARATOR,
                                       br_pid(), ++bs->shot_seq);
        }
        g_autofree char *dir = g_path_get_dirname(out_path);
        if (dir && *dir) {
            g_mkdir_with_parents(dir, 0755);
        }
        g_autoptr(GError) ferr = NULL;
        if (!g_file_set_contents(out_path, (const char *)png, (gssize)png_len, &ferr)) {
            g_free(png);
            return g_strdup_printf("browser shot: failed to save %s: %s", out_path,
                                   ferr ? ferr->message : "write error");
        }
        g_free(png);
        (void)detail;
        *kind = "out";
        g_autofree char *warn = (!nowait && !si.settled) ? br_format_settle_warning(&si) : NULL;
        return g_strdup_printf(
            "browser shot: saved %s (%zu bytes, %dx%d%s)%s%s", out_path,
            (size_t)png_len, bs->width, bs->height,
            full ? " full" : (bs->mobile ? " mobile" : ""), warn ? ", warning: " : "",
            warn ? warn : "");
    }

    if (g_ascii_strcasecmp(sub, "click") == 0) {
        if (toks->len < 2) {
            return g_strdup("browser click: usage: &browser click <ref|css> [snapshot]");
        }
        bool want_snapshot = false;
        for (guint i = 2; i < toks->len; i++) {
            if (g_ascii_strcasecmp(toks->pdata[i], "snapshot") == 0) {
                want_snapshot = true;
            }
        }
        g_autofree char *url_before = g_strdup(bs->current_url ? bs->current_url : "");
        g_autofree char *sel = br_selector_js_expr(toks->pdata[1]);
        g_autofree char *qsel = br_json_escape_str(sel);
        g_autofree char *js = g_strdup_printf(
            "(() => {"
            "  const el = document.querySelector(%s);"
            "  if (!el) return null;"
            "  el.scrollIntoView({block:'center',inline:'center'});"
            "  const r = el.getBoundingClientRect();"
            "  return JSON.stringify({x:r.left+r.width/2,y:r.top+r.height/2});"
            "})()",
            qsel);
        g_autofree char *pt_js = NULL;
        if (!br_eval_js(bs, tc, js, 10000, &pt_js, &err) || !pt_js || g_str_equal(pt_js, "null")) {
            bool yld = false;
            if (!br_wait_condition(bs, tc, BR_WAIT_SELECTOR, toks->pdata[1], 3000, &yld, NULL)) {
                return g_strdup_printf("browser click: element not found: %s",
                                       (const char *)toks->pdata[1]);
            }
            g_clear_pointer(&pt_js, g_free);
            g_clear_pointer(&err, g_free);
            if (!br_eval_js(bs, tc, js, 10000, &pt_js, &err) || !pt_js ||
                g_str_equal(pt_js, "null")) {
                return g_strdup_printf("browser click: element not found: %s",
                                       (const char *)toks->pdata[1]);
            }
        }
        g_autoptr(JsonParser) p = json_parser_new();
        JsonNode *proot = NULL;
        if (!json_parser_load_from_data(p, pt_js, -1, NULL) ||
            !(proot = json_parser_get_root(p)) || !JSON_NODE_HOLDS_OBJECT(proot)) {
            return g_strdup("browser click: failed to compute element bounds");
        }
        JsonObject *po = json_node_get_object(proot);
        if (!json_object_has_member(po, "x") || !json_object_has_member(po, "y")) {
            return g_strdup("browser click: invalid element bounds");
        }
        double x = json_object_get_double_member(po, "x");
        double y = json_object_get_double_member(po, "y");
        g_autofree char *mv = g_strdup_printf("{\"type\":\"mouseMoved\",\"x\":%.1f,\"y\":%.1f}", x, y);
        g_autofree char *dn = g_strdup_printf(
            "{\"type\":\"mousePressed\",\"x\":%.1f,\"y\":%.1f,\"button\":\"left\",\"clickCount\":1}",
            x, y);
        g_autofree char *up = g_strdup_printf(
            "{\"type\":\"mouseReleased\",\"x\":%.1f,\"y\":%.1f,\"button\":\"left\",\"clickCount\":1}",
            x, y);
        br_cdp_call(bs, tc, "Input.dispatchMouseEvent", mv, 5000, NULL, NULL);
        br_cdp_call(bs, tc, "Input.dispatchMouseEvent", dn, 5000, NULL, NULL);
        br_cdp_call(bs, tc, "Input.dispatchMouseEvent", up, 5000, NULL, NULL);
        br_pump_events(bs, tc, 150, false);
        br_drain_events(bs, tc);
        br_prune_stale_reqs(bs, 25 * G_USEC_PER_SEC);
        guint inflight = bs->inflight_reqs ? g_hash_table_size(bs->inflight_reqs) : 0;
        if (bs->page_loading || inflight > 0) {
            br_wait_settled(bs, tc, 8000, 250, NULL);
        } else {
            br_wait_raf(bs, tc);
        }
        g_autofree char *meta_js = NULL;
        g_autofree char *cur_url = g_strdup(bs->current_url ? bs->current_url : "");
        g_autofree char *cur_title = g_strdup("");
        if (br_eval_js(bs, tc, "JSON.stringify({url:location.href,title:document.title})", 5000,
                       &meta_js, NULL) &&
            meta_js && *meta_js) {
            g_autoptr(JsonParser) mp = json_parser_new();
            if (json_parser_load_from_data(mp, meta_js, -1, NULL)) {
                JsonObject *mo = json_node_get_object(json_parser_get_root(mp));
                const char *u = br_jstr(mo, "url");
                const char *ti = br_jstr(mo, "title");
                if (u && *u) {
                    g_free(cur_url);
                    cur_url = g_strdup(u);
                    g_free(bs->current_url);
                    bs->current_url = g_strdup(u);
                }
                if (ti) {
                    g_free(cur_title);
                    cur_title = g_strdup(ti);
                }
            }
        }
        bool url_changed = !g_str_equal(url_before, cur_url);
        *kind = "out";
        if (want_snapshot || url_changed) {
            g_autofree char *snap = br_take_snapshot(bs, tc, 60);
            g_autofree char *esc = tools_escape_sigils(snap);
            return g_strdup_printf("browser click %s (%.0f, %.0f)\n%s",
                                   (const char *)toks->pdata[1], x, y, esc);
        }
        g_autofree char *esc_url = tools_escape_sigils(cur_url);
        g_autofree char *esc_title = tools_escape_sigils(cur_title);
        return g_strdup_printf(
            "browser click %s (%.0f, %.0f) — url=%s title=\"%s\" (console=%u, net_errors=%u)",
            (const char *)toks->pdata[1], x, y, esc_url, esc_title, bs->console_logs->len,
            bs->network_errors->len);
    }

    if (g_ascii_strcasecmp(sub, "hover") == 0) {
        if (toks->len < 2) {
            return g_strdup("browser hover: usage: &browser hover <ref|css>");
        }
        g_autofree char *sel = br_selector_js_expr(toks->pdata[1]);
        g_autofree char *qsel = br_json_escape_str(sel);
        g_autofree char *js = g_strdup_printf(
            "(() => {"
            "  const el = document.querySelector(%s);"
            "  if (!el) return null;"
            "  el.scrollIntoView({block:'center',inline:'center'});"
            "  const r = el.getBoundingClientRect();"
            "  return JSON.stringify({x:r.left+r.width/2,y:r.top+r.height/2});"
            "})()",
            qsel);
        g_autofree char *pt_js = NULL;
        if (!br_eval_js(bs, tc, js, 10000, &pt_js, &err) || !pt_js || g_str_equal(pt_js, "null")) {
            bool yld = false;
            if (!br_wait_condition(bs, tc, BR_WAIT_SELECTOR, toks->pdata[1], 3000, &yld, NULL)) {
                return g_strdup_printf("browser hover: element not found: %s",
                                       (const char *)toks->pdata[1]);
            }
            g_clear_pointer(&pt_js, g_free);
            g_clear_pointer(&err, g_free);
            if (!br_eval_js(bs, tc, js, 10000, &pt_js, &err) || !pt_js ||
                g_str_equal(pt_js, "null")) {
                return g_strdup_printf("browser hover: element not found: %s",
                                       (const char *)toks->pdata[1]);
            }
        }
        g_autoptr(JsonParser) p = json_parser_new();
        JsonNode *proot = NULL;
        if (!json_parser_load_from_data(p, pt_js, -1, NULL) ||
            !(proot = json_parser_get_root(p)) || !JSON_NODE_HOLDS_OBJECT(proot)) {
            return g_strdup("browser hover: failed to compute element bounds");
        }
        JsonObject *po = json_node_get_object(proot);
        if (!json_object_has_member(po, "x") || !json_object_has_member(po, "y")) {
            return g_strdup("browser hover: invalid element bounds");
        }
        double x = json_object_get_double_member(po, "x");
        double y = json_object_get_double_member(po, "y");
        g_autofree char *mv = g_strdup_printf("{\"type\":\"mouseMoved\",\"x\":%.1f,\"y\":%.1f}", x, y);
        if (!br_cdp_call(bs, tc, "Input.dispatchMouseEvent", mv, 5000, NULL, &err)) {
            return g_strdup_printf("browser hover: %s", err ? err : "failed");
        }
        br_pump_events(bs, tc, 100, false);
        br_wait_raf(bs, tc);
        *kind = "out";
        return g_strdup_printf("browser hover %s (%.0f, %.0f)", (const char *)toks->pdata[1], x, y);
    }

    if (g_ascii_strcasecmp(sub, "select") == 0) {
        if (toks->len < 3) {
            return g_strdup("browser select: usage: &browser select <ref|css> <value>");
        }
        g_autoptr(GString) vbuf = g_string_new(NULL);
        for (guint i = 2; i < toks->len; i++) {
            if (vbuf->len > 0) {
                g_string_append_c(vbuf, ' ');
            }
            g_string_append(vbuf, toks->pdata[i]);
        }
        g_autofree char *sel = br_selector_js_expr(toks->pdata[1]);
        g_autofree char *qsel = br_json_escape_str(sel);
        g_autofree char *qval = br_json_escape_str(vbuf->str);
        g_autofree char *js = g_strdup_printf(
            "(() => {"
            "  const el = document.querySelector(%s);"
            "  if (!el || el.tagName.toLowerCase() !== 'select') return JSON.stringify({ok:false,err:'select element not found'});"
            "  const want = %s;"
            "  const opts = Array.from(el.options || []);"
            "  const match = opts.find(o => o.value === want) || opts.find(o => (o.textContent || '').trim() === want) || opts.find(o => (o.textContent || '').trim().toLowerCase() === want.toLowerCase());"
            "  if (!match) return JSON.stringify({ok:false,err:'option not found: ' + want});"
            "  el.value = match.value;"
            "  el.dispatchEvent(new Event('input',{bubbles:true}));"
            "  el.dispatchEvent(new Event('change',{bubbles:true}));"
            "  return JSON.stringify({ok:true,value:match.value,label:(match.textContent||'').trim()});"
            "})()",
            qsel, qval);
        g_autofree char *rjs = NULL;
        if (!br_eval_js(bs, tc, js, 10000, &rjs, &err) || !rjs) {
            return g_strdup_printf("browser select: %s", err ? err : "failed");
        }
        g_autoptr(JsonParser) p = json_parser_new();
        JsonNode *rroot = NULL;
        if (json_parser_load_from_data(p, rjs, -1, NULL) &&
            (rroot = json_parser_get_root(p)) != NULL && JSON_NODE_HOLDS_OBJECT(rroot)) {
            JsonObject *ro = json_node_get_object(rroot);
            if (json_object_has_member(ro, "ok") &&
                JSON_NODE_HOLDS_VALUE(json_object_get_member(ro, "ok")) &&
                json_object_get_boolean_member(ro, "ok")) {
                *kind = "out";
                const char *val = br_jstr(ro, "value");
                const char *lbl = br_jstr(ro, "label");
                return g_strdup_printf("browser select %s -> %s (\"%s\")",
                                       (const char *)toks->pdata[1], val ? val : "",
                                       lbl ? lbl : "");
            }
            const char *re = br_jstr(ro, "err");
            return g_strdup_printf("browser select: %s", re ? re : "failed");
        }
        return g_strdup("browser select: unexpected response");
    }

    if (g_ascii_strcasecmp(sub, "back") == 0 || g_ascii_strcasecmp(sub, "forward") == 0) {
        bool go_back = g_ascii_strcasecmp(sub, "back") == 0;
        JsonNode *hres = NULL;
        if (!br_cdp_call(bs, tc, "Page.getNavigationHistory", "{}", 10000, &hres, &err) || !hres ||
            !JSON_NODE_HOLDS_OBJECT(hres)) {
            if (hres) json_node_free(hres);
            return g_strdup_printf("browser %s: %s", sub, err ? err : "failed to get history");
        }
        JsonObject *ho = json_node_get_object(hres);
        gint64 idx = json_object_has_member(ho, "currentIndex")
                         ? json_object_get_int_member(ho, "currentIndex")
                         : -1;
        JsonArray *entries = json_object_has_member(ho, "entries") &&
                                     JSON_NODE_HOLDS_ARRAY(json_object_get_member(ho, "entries"))
                                 ? json_object_get_array_member(ho, "entries")
                                 : NULL;
        gint64 target_idx = go_back ? idx - 1 : idx + 1;
        guint elen = entries ? json_array_get_length(entries) : 0;
        if (!entries || target_idx < 0 || (guint)target_idx >= elen) {
            json_node_free(hres);
            return g_strdup_printf("browser %s: no %s history entry", sub,
                                   go_back ? "previous" : "next");
        }
        JsonObject *ent = json_array_get_object_element(entries, (guint)target_idx);
        gint64 entry_id = ent ? json_object_get_int_member(ent, "id") : -1;
        const char *ent_url = ent ? br_jstr(ent, "url") : NULL;
        g_autofree char *turl = g_strdup(ent_url ? ent_url : "");
        json_node_free(hres);
        if (bs->inflight_reqs) {
            g_hash_table_remove_all(bs->inflight_reqs);
        }
        if (!browser_urls_same_document(bs->current_url, turl)) {
            br_clear_page_logs(bs);
        }
        bs->load_fired = false;
        bs->page_loading = true;
        bs->last_net_activity_us = g_get_monotonic_time();
        g_autofree char *params = g_strdup_printf("{\"entryId\":%" G_GINT64_FORMAT "}", entry_id);
        if (!br_cdp_call(bs, tc, "Page.navigateToHistoryEntry", params, 15000, NULL, &err)) {
            return g_strdup_printf("browser %s: %s", sub, err ? err : "navigation failed");
        }
        if (*turl) {
            g_free(bs->current_url);
            bs->current_url = g_strdup(turl);
        }
        BrowserSettleInfo si = {0};
        br_wait_settled(bs, tc, 10000, 250, &si);
        *kind = "out";
        g_autofree char *snap = br_take_snapshot(bs, tc, 60);
        g_autofree char *esc = tools_escape_sigils(snap);
        return g_strdup_printf("browser %s\n%s", sub, esc);
    }

    if (g_ascii_strcasecmp(sub, "reload") == 0) {
        if (bs->inflight_reqs) {
            g_hash_table_remove_all(bs->inflight_reqs);
        }
        br_clear_page_logs(bs);
        bs->load_fired = false;
        bs->page_loading = true;
        bs->last_net_activity_us = g_get_monotonic_time();
        if (!br_cdp_call(bs, tc, "Page.reload", "{}", 15000, NULL, &err)) {
            return g_strdup_printf("browser reload: %s", err ? err : "failed");
        }
        BrowserSettleInfo si = {0};
        br_wait_settled(bs, tc, 15000, 300, &si);
        *kind = "out";
        g_autofree char *snap = br_take_snapshot(bs, tc, 60);
        g_autofree char *esc = tools_escape_sigils(snap);
        return g_strdup_printf("browser reload\n%s", esc);
    }

    if (g_ascii_strcasecmp(sub, "type") == 0) {
        if (toks->len < 2) {
            return g_strdup("browser type: usage: &browser type <ref|css> [clear] [enter] [text=<str>|<text>] (or body)");
        }
        bool do_clear = false, do_enter = false;
        const char *flag_text = NULL;
        g_autoptr(GString) inline_buf = g_string_new(NULL);
        for (guint i = 2; i < toks->len; i++) {
            const char *t = toks->pdata[i];
            if (g_str_equal(t, "clear")) {
                do_clear = true;
            } else if (g_str_equal(t, "enter")) {
                do_enter = true;
            } else if (g_str_has_prefix(t, "text=")) {
                flag_text = t + 5;
            } else {
                if (inline_buf->len > 0) {
                    g_string_append_c(inline_buf, ' ');
                }
                g_string_append(inline_buf, t);
            }
        }
        const char *txt = (body && *body) ? body : (flag_text ? flag_text : inline_buf->str);
        if ((!txt || !*txt) && !do_clear && !do_enter) {
            return g_strdup("browser type: empty text — pass text in body or inline after selector");
        }
        g_autofree char *sel = br_selector_js_expr(toks->pdata[1]);
        g_autofree char *qsel = br_json_escape_str(sel);
        g_autofree char *js = g_strdup_printf(
            "(() => {"
            "  const el = document.querySelector(%s);"
            "  if (!el) return false;"
            "  el.scrollIntoView({block:'center'});"
            "  el.focus();"
            "  if (%s) {"
            "    if ('value' in el) { el.value = ''; el.dispatchEvent(new Event('input',{bubbles:true})); el.dispatchEvent(new Event('change',{bubbles:true})); }"
            "    else if (el.isContentEditable) { el.textContent = ''; }"
            "  }"
            "  return true;"
            "})()",
            qsel, do_clear ? "true" : "false");
        g_autofree char *fres = NULL;
        if (!br_eval_js(bs, tc, js, 10000, &fres, &err) || !fres || !g_str_equal(fres, "true")) {
            return g_strdup_printf("browser type: element not found: %s",
                                   (const char *)toks->pdata[1]);
        }
        if (txt && *txt) {
            g_autofree char *qtxt = br_json_escape_str(txt);
            g_autofree char *ip = g_strdup_printf("{\"text\":%s}", qtxt);
            if (!br_cdp_call(bs, tc, "Input.insertText", ip, 10000, NULL, &err)) {
                return g_strdup_printf("browser type: %s", err ? err : "insertText failed");
            }
        }
        if (do_enter) {
            br_dispatch_key(bs, tc, "Enter", NULL);
            br_pump_events(bs, tc, 150, false);
            br_drain_events(bs, tc);
            br_prune_stale_reqs(bs, 25 * G_USEC_PER_SEC);
            guint inflight = bs->inflight_reqs ? g_hash_table_size(bs->inflight_reqs) : 0;
            if (bs->page_loading || inflight > 0) {
                br_wait_settled(bs, tc, 8000, 250, NULL);
            }
        }
        *kind = "out";
        return g_strdup_printf("browser type %s (%zu chars%s%s)", (const char *)toks->pdata[1],
                               txt ? strlen(txt) : 0, do_clear ? ", cleared" : "",
                               do_enter ? ", enter" : "");
    }

    if (g_ascii_strcasecmp(sub, "key") == 0) {
        if (toks->len < 2) {
            return g_strdup("browser key: usage: &browser key <Enter|Escape|Tab|ArrowDown|...>");
        }
        if (!br_dispatch_key(bs, tc, toks->pdata[1], &err)) {
            return g_strdup_printf("browser key: %s", err ? err : "failed");
        }
        br_pump_events(bs, tc, 150, false);
        *kind = "out";
        return g_strdup_printf("browser key %s", (const char *)toks->pdata[1]);
    }

    if (g_ascii_strcasecmp(sub, "scroll") == 0) {
        const char *dir = toks->len >= 2 ? toks->pdata[1] : "down";
        g_autofree char *js = NULL;
        if (g_ascii_strcasecmp(dir, "top") == 0) {
            js = g_strdup("(() => { window.scrollTo(0, 0); return `${window.scrollY}/${document.documentElement.scrollHeight}`; })()");
        } else if (g_ascii_strcasecmp(dir, "bottom") == 0) {
            js = g_strdup("(() => { window.scrollTo(0, document.documentElement.scrollHeight); return `${window.scrollY}/${document.documentElement.scrollHeight}`; })()");
        } else if (g_ascii_strcasecmp(dir, "up") == 0) {
            js = g_strdup("(() => { window.scrollBy(0, -Math.round(window.innerHeight*0.8)); return `${window.scrollY}/${document.documentElement.scrollHeight}`; })()");
        } else if (g_ascii_strcasecmp(dir, "down") == 0) {
            js = g_strdup("(() => { window.scrollBy(0, Math.round(window.innerHeight*0.8)); return `${window.scrollY}/${document.documentElement.scrollHeight}`; })()");
        } else {
            int dy = atoi(dir);
            js = g_strdup_printf("(() => { window.scrollBy(0, %d); return `${window.scrollY}/${document.documentElement.scrollHeight}`; })()", dy);
        }
        g_autofree char *pos = NULL;
        if (!br_eval_js(bs, tc, js, 5000, &pos, &err)) {
            return g_strdup_printf("browser scroll: %s", err ? err : "failed");
        }
        br_pump_events(bs, tc, 100, false);
        br_wait_raf(bs, tc);
        *kind = "out";
        return g_strdup_printf("browser scroll %s -> %s", dir, pos ? pos : "ok");
    }

    if (g_ascii_strcasecmp(sub, "resize") == 0) {
        if (toks->len < 3) {
            return g_strdup("browser resize: usage: &browser resize <width> <height> [mobile]");
        }
        bs->width = CLAMP(atoi(toks->pdata[1]), 240, 4096);
        bs->height = CLAMP(atoi(toks->pdata[2]), 240, 4096);
        bs->mobile = (toks->len >= 4 && g_ascii_strcasecmp(toks->pdata[3], "mobile") == 0);
        g_autofree char *vp = g_strdup_printf(
            "{\"width\":%d,\"height\":%d,\"deviceScaleFactor\":%d,\"mobile\":%s}", bs->width,
            bs->height, bs->mobile ? 2 : 1, bs->mobile ? "true" : "false");
        if (!br_cdp_call(bs, tc, "Emulation.setDeviceMetricsOverride", vp, 10000, NULL, &err)) {
            return g_strdup_printf("browser resize: %s", err ? err : "failed");
        }
        br_pump_events(bs, tc, 100, false);
        br_wait_raf(bs, tc);
        *kind = "out";
        return g_strdup_printf("browser resize: %dx%d%s", bs->width, bs->height,
                               bs->mobile ? " (mobile)" : "");
    }

    if (g_ascii_strcasecmp(sub, "eval") == 0 || g_ascii_strcasecmp(sub, "js") == 0) {
        int timeout_ms = 15000;
        const char *p = argument ? argument : "";
        while (*p && g_ascii_isspace((guchar)*p)) {
            p++;
        }
        // Skip subcommand token ("eval" or "js")
        while (*p && !g_ascii_isspace((guchar)*p)) {
            p++;
        }
        while (*p && g_ascii_isspace((guchar)*p)) {
            p++;
        }
        // Optional leading timeout=<ms> flag
        if (g_str_has_prefix(p, "timeout=")) {
            const char *eq = p + 8;
            char *endp = NULL;
            long tv = strtol(eq, &endp, 10);
            if (endp > eq && (*endp == '\0' || g_ascii_isspace((guchar)*endp))) {
                timeout_ms = CLAMP((int)tv, 500, 60000);
                p = endp;
                while (*p && g_ascii_isspace((guchar)*p)) {
                    p++;
                }
            }
        }
        const char *code = (body && *body) ? body : (*p ? p : NULL);
        if (!code || !*code) {
            return g_strdup(
                "browser eval/js: empty JavaScript (pass inline expression or body)");
        }
        g_autofree char *val = NULL;
        if (!br_eval_console(bs, tc, code, timeout_ms, &val, &err)) {
            g_autofree char *esc_err = tools_escape_sigils(err ? err : "failed");
            return g_strdup_printf("browser %s error: %s", sub, esc_err);
        }
        *kind = "out";
        g_autofree char *esc = tools_escape_sigils(val ? val : "undefined");
        return g_strdup_printf("browser %s\n%s", sub, esc);
    }

    if (g_ascii_strcasecmp(sub, "console") == 0) {
        bool clear = toks->len >= 2 && g_ascii_strcasecmp(toks->pdata[1], "clear") == 0;
        br_pump_events(bs, tc, 100, false);
        GString *out = g_string_new(NULL);
        g_string_append_printf(out, "browser console (%u console, %u network errors)",
                               bs->console_logs->len, bs->network_errors->len);
        for (guint i = 0; i < bs->console_logs->len; i++) {
            g_string_append_printf(out, "\n%s", (const char *)bs->console_logs->pdata[i]);
        }
        for (guint i = 0; i < bs->network_errors->len; i++) {
            g_string_append_printf(out, "\n%s", (const char *)bs->network_errors->pdata[i]);
        }
        if (clear) {
            g_ptr_array_set_size(bs->console_logs, 0);
            g_ptr_array_set_size(bs->network_errors, 0);
            g_string_append(out, "\n(cleared)");
        }
        *kind = "out";
        g_autofree char *esc = tools_escape_sigils(out->str);
        g_string_free(out, true);
        return g_steal_pointer(&esc);
    }

    return g_strdup_printf(
        "browser: unknown subcommand '%s' (use open, shot, wait, snapshot, click, hover, select, "
        "type, key, scroll, back, forward, reload, resize, eval, js, console, status, close)",
        sub);
}
