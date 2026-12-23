#include "browser.h"
#include "llm.h"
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
    int width;
    int height;
    bool mobile;
    int next_id;
    int shot_seq;
    bool load_fired;
    bool ws_open;
    br_sock_t sock;
    GByteArray *ws_rx;
    GPtrArray *console_logs;   // char*
    GPtrArray *network_errors; // char*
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

static bool br_cancelled(const ToolContext *tc) {
    return tc && tc->cancel_flag && g_atomic_int_get(tc->cancel_flag) != 0;
}

static void br_rm_tree(const char *path) {
    if (!path || !*path || !g_file_test(path, G_FILE_TEST_EXISTS)) {
        return;
    }
    if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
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
    if (bs->ws_rx) {
        g_byte_array_set_size(bs->ws_rx, 0);
    }
}

void browser_session_free(BrowserSession *bs) {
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
            waitpid(bs->pid, &st, 0);
            bs->pid = -1;
        }
    }
#endif
    if (bs->profile_dir && *bs->profile_dir) {
        br_rm_tree(bs->profile_dir);
    }
    g_free(bs->exe_path);
    g_free(bs->profile_dir);
    g_free(bs->ws_url);
    g_free(bs->current_url);
    if (bs->ws_rx) {
        g_byte_array_free(bs->ws_rx, TRUE);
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
    BrowserSession *bs = g_new0(BrowserSession, 1);
    bs->sock = BR_INVALID_SOCK;
    bs->width = 1280;
    bs->height = 800;
    bs->next_id = 1;
    bs->ws_rx = g_byte_array_new();
    bs->console_logs = g_ptr_array_new_with_free_func(g_free);
    bs->network_errors = g_ptr_array_new_with_free_func(g_free);
#ifndef _WIN32
    bs->pid = -1;
    bs->stderr_r = -1;
#endif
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
#else
        ssize_t sent = send(sock, p, MIN(len, 65536u), MSG_NOSIGNAL);
#endif
        if (sent <= 0) {
            return false;
        }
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
    GByteArray *frag = g_byte_array_new();
    bool in_frag = false;
    for (;;) {
        while (bs->ws_rx->len < 2) {
            if (br_recv_more(bs, tc, deadline_us, err_out) < 0) {
                g_byte_array_free(frag, TRUE);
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
                    g_byte_array_free(frag, TRUE);
                    return false;
                }
            }
            buf = bs->ws_rx->data;
            plen = ((uint64_t)buf[2] << 8) | (uint64_t)buf[3];
            hlen = 4;
        } else if (plen == 127) {
            while (bs->ws_rx->len < 10) {
                if (br_recv_more(bs, tc, deadline_us, err_out) < 0) {
                    g_byte_array_free(frag, TRUE);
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
            g_byte_array_free(frag, TRUE);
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
                g_byte_array_free(frag, TRUE);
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
            g_byte_array_free(frag, TRUE);
            br_ws_close(bs);
            if (err_out) {
                *err_out = g_strdup("browser CDP connection closed by remote");
            }
            return false;
        }
        if (opcode == 0x1 || opcode == 0x2) {
            g_byte_array_set_size(frag, 0);
            if (plen > 0) {
                g_byte_array_append(frag, payload, (guint)plen);
            }
            if (fin) {
                guint8 nul = 0;
                g_byte_array_append(frag, &nul, 1);
                *msg_out = (char *)g_byte_array_free(frag, FALSE);
                return true;
            }
            in_frag = true;
        } else if (opcode == 0x0 && in_frag) {
            if (frag->len + plen > BR_MAX_WS_PAYLOAD) {
                g_byte_array_free(frag, TRUE);
                if (err_out) {
                    *err_out = g_strdup("browser fragmented message exceeded 32 MiB");
                }
                br_ws_close(bs);
                return false;
            }
            if (plen > 0) {
                g_byte_array_append(frag, payload, (guint)plen);
            }
            if (fin) {
                guint8 nul = 0;
                g_byte_array_append(frag, &nul, 1);
                *msg_out = (char *)g_byte_array_free(frag, FALSE);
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
    } else if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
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
                bool ok101 = strstr(tmp, " 101 ") != NULL || strstr(tmp, " 101\r\n") != NULL;
                g_byte_array_remove_range(bs->ws_rx, 0, (guint)consumed);
                if (!ok101) {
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
    g_free(bs->ws_url);
    bs->ws_url = g_strdup(ws_url);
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

static void br_handle_event(BrowserSession *bs, const char *method, JsonObject *params) {
    if (!bs || !method) {
        return;
    }
    if (g_str_equal(method, "Page.loadEventFired")) {
        bs->load_fired = true;
        return;
    }
    if (!params) {
        return;
    }
    if (g_str_equal(method, "Runtime.consoleAPICalled")) {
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
        ring_push(bs->console_logs, g_string_free(line, false));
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
        ring_push(bs->console_logs,
                  g_strdup_printf("[exception] %s%s%s", txt ? txt : "exception",
                                  (ex_desc && *ex_desc) ? ": " : "", ex_desc ? ex_desc : ""));
    } else if (g_str_equal(method, "Network.loadingFailed")) {
        const char *err_txt = br_jstr(params, "errorText");
        const char *type = br_jstr(params, "type");
        ring_push(bs->network_errors,
                  g_strdup_printf("[net-fail %s] %s", type ? type : "req",
                                  err_txt ? err_txt : "failed"));
    } else if (g_str_equal(method, "Network.responseReceived")) {
        if (json_object_has_member(params, "response") &&
            JSON_NODE_HOLDS_OBJECT(json_object_get_member(params, "response"))) {
            JsonObject *resp = json_object_get_object_member(params, "response");
            gint64 status =
                json_object_has_member(resp, "status") ? json_object_get_int_member(resp, "status") : 0;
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
        g_autoptr(JsonParser) p = json_parser_new();
        if (json_parser_load_from_data(p, msg, -1, NULL)) {
            JsonNode *root = json_parser_get_root(p);
            if (root && JSON_NODE_HOLDS_OBJECT(root)) {
                JsonObject *ro = json_node_get_object(root);
                const char *em = br_jstr(ro, "method");
                if (em) {
                    JsonObject *params =
                        (json_object_has_member(ro, "params") &&
                         JSON_NODE_HOLDS_OBJECT(json_object_get_member(ro, "params")))
                            ? json_object_get_object_member(ro, "params")
                            : NULL;
                    br_handle_event(bs, em, params);
                }
            }
        }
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
    SECURITY_ATTRIBUTES sa = {.nLength = sizeof sa, .bInheritHandle = TRUE};
    HANDLE h_err_r = NULL, h_err_w = NULL;
    if (!CreatePipe(&h_err_r, &h_err_w, &sa, 0)) {
        if (err_out) {
            *err_out = g_strdup("failed to create browser stderr pipe");
        }
        return false;
    }
    SetHandleInformation(h_err_r, HANDLE_FLAG_INHERIT, 0);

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
    si.hStdOutput = h_err_w;
    si.hStdError = h_err_w;
    si.hStdInput = (h_nul != INVALID_HANDLE_VALUE) ? h_nul : INVALID_HANDLE_VALUE;
    PROCESS_INFORMATION pi = {0};
    BOOL ok = CreateProcessW(NULL, (LPWSTR)wcmd, NULL, NULL, TRUE,
                             CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP, NULL, NULL, &si, &pi);
    CloseHandle(h_err_w);
    if (h_nul != INVALID_HANDLE_VALUE) {
        CloseHandle(h_nul);
    }
    if (!ok) {
        DWORD le = GetLastError();
        CloseHandle(h_err_r);
        if (err_out) {
            *err_out = g_strdup_printf("failed to launch browser (Win32 error %lu)",
                                       (unsigned long)le);
        }
        return false;
    }
    CloseHandle(pi.hThread);
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jli = {0};
        jli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jli, sizeof jli);
        AssignProcessToJobObject(job, pi.hProcess);
    }
    bs->proc = pi.hProcess;
    bs->job = job;
    bs->stderr_r = h_err_r;

    gint64 deadline = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;
    while (g_get_monotonic_time() < deadline && !br_cancelled(tc)) {
        DWORD avail = 0;
        char tmp[2048];
        while (PeekNamedPipe(bs->stderr_r, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            DWORD got = 0;
            if (ReadFile(bs->stderr_r, tmp, (DWORD)MIN(avail, sizeof tmp - 1), &got, NULL) &&
                got > 0) {
                tmp[got] = '\0';
                g_string_append(stderr_buf, tmp);
            } else {
                break;
            }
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
    int ep[2];
    if (pipe(ep) != 0) {
        if (err_out) {
            *err_out = g_strdup("failed to create browser stderr pipe");
        }
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(ep[0]);
        close(ep[1]);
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
        dup2(ep[1], STDOUT_FILENO);
        dup2(ep[1], STDERR_FILENO);
        close(ep[0]);
        close(ep[1]);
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
    close(ep[1]);
    bs->pid = pid;
    bs->stderr_r = ep[0];

    gint64 deadline = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;
    while (g_get_monotonic_time() < deadline && !br_cancelled(tc)) {
        struct pollfd pfd = {.fd = bs->stderr_r, .events = POLLIN};
        int pr = poll(&pfd, 1, 40);
        if (pr > 0 && (pfd.revents & POLLIN)) {
            char tmp[2048];
            ssize_t r = read(bs->stderr_r, tmp, sizeof tmp - 1);
            if (r > 0) {
                tmp[r] = '\0';
                g_string_append(stderr_buf, tmp);
            }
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
        return false;
    }
    return br_enable_domains(bs, tc, err_out);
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
            const char *txt = br_jstr(ed, "text");
            if (err_out) {
                *err_out = g_strdup(txt ? txt : "JS exception");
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
    JsonObject *o = json_node_get_object(json_parser_get_root(p));
    GString *out = g_string_new(NULL);
    g_string_append_printf(out, "url: %s\ntitle: %s\nviewport: %dx%d (page %dx%d)",
                           br_jstr(o, "url") ? br_jstr(o, "url") : "",
                           br_jstr(o, "title") ? br_jstr(o, "title") : "",
                           (int)json_object_get_int_member(o, "vw"),
                           (int)json_object_get_int_member(o, "vh"),
                           (int)json_object_get_int_member(o, "sw"),
                           (int)json_object_get_int_member(o, "sh"));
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
            "browser usage: &browser open <url> | shot [full] [selector=<css>] [detail=low|high] "
            "[save=<path>] | snapshot | click <ref|css> | type <ref|css> [clear] [enter] | "
            "key <name> | scroll <dir|px> | resize <w> <h> [mobile] | eval | console [clear] | "
            "status | close");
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
        return g_strdup_printf(
            "browser status: running (exe=%s, url=%s, viewport=%dx%d%s, console=%u, net_errors=%u)",
            bs->exe_path ? bs->exe_path : (exe ? exe : "attached"),
            bs->current_url ? bs->current_url : "about:blank", bs->width, bs->height,
            bs->mobile ? " mobile" : "", bs->console_logs->len, bs->network_errors->len);
    }

    g_autofree char *err = NULL;
    if (!br_ensure_launched(tc, &err)) {
        return g_strdup_printf("browser %s: %s", sub, err ? err : "failed to launch browser");
    }
    BrowserSession *bs = tc->browser;

    if (g_ascii_strcasecmp(sub, "open") == 0) {
        if (toks->len < 2) {
            return g_strdup("browser open: usage: &browser open <url> [w=1280] [h=800] [wait=400]");
        }
        const char *url = toks->pdata[1];
        int wait_ms = 400;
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
                wait_ms = CLAMP(atoi(t + 5), 0, 10000);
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
        bs->load_fired = false;
        g_autofree char *qurl = br_json_escape_str(url);
        g_autofree char *params = g_strdup_printf("{\"url\":%s}", qurl);
        JsonNode *res = NULL;
        if (!br_cdp_call(bs, tc, "Page.navigate", params, 20000, &res, &err)) {
            if (res) json_node_free(res);
            return g_strdup_printf("browser open: %s", err ? err : "navigation failed");
        }
        if (res) json_node_free(res);
        g_free(bs->current_url);
        bs->current_url = g_strdup(url);
        br_pump_events(bs, tc, 15000, true);
        if (wait_ms > 0) {
            br_pump_events(bs, tc, wait_ms, false);
        }
        g_autofree char *snap = br_take_snapshot(bs, tc, 80);
        *kind = "out";
        g_autofree char *esc = tools_escape_sigils(snap);
        return g_strdup_printf("browser open %s\n%s", url, esc);
    }

    if (g_ascii_strcasecmp(sub, "snapshot") == 0) {
        int max_els = 80;
        for (guint i = 1; i < toks->len; i++) {
            if (g_str_has_prefix(toks->pdata[i], "max=")) {
                max_els = atoi((const char *)toks->pdata[i] + 4);
            }
        }
        g_autofree char *snap = br_take_snapshot(bs, tc, max_els);
        *kind = "out";
        g_autofree char *esc = tools_escape_sigils(snap);
        return g_strdup_printf("browser snapshot\n%s", esc);
    }

    if (g_ascii_strcasecmp(sub, "shot") == 0 || g_ascii_strcasecmp(sub, "screenshot") == 0) {
        bool full = false;
        const char *selector = NULL;
        const char *detail = NULL;
        const char *save_path = NULL;
        for (guint i = 1; i < toks->len; i++) {
            const char *t = toks->pdata[i];
            if (g_str_equal(t, "full")) {
                full = true;
            } else if (g_str_has_prefix(t, "selector=")) {
                selector = t + 9;
            } else if (g_str_has_prefix(t, "detail=")) {
                detail = t + 7;
            } else if (g_str_has_prefix(t, "save=")) {
                save_path = t + 5;
            }
        }
        g_autofree char *clip_json = NULL;
        if (selector && *selector) {
            g_autofree char *sel = br_selector_js_expr(selector);
            g_autofree char *qsel = br_json_escape_str(sel);
            g_autofree char *js = g_strdup_printf(
                "(() => {"
                "  const el = document.querySelector(%s);"
                "  if (!el) return null;"
                "  el.scrollIntoView({block:'center'});"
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
        if (full && !clip_json) {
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
            g_autofree char *norm = g_strdup(out_path);
            for (char *p = norm; *p; p++) {
                if (*p == '\\') *p = '/';
            }
            g_autofree char *low = g_ascii_strdown(norm, -1);
            g_autofree char *base = g_path_get_basename(low);
            const char *col = strstr(low, "/.colosseum/");
            bool blocked = strstr(low, "/.git/") || g_str_has_suffix(low, "/.git") ||
                           g_str_equal(base, ".env") || g_str_has_prefix(base, ".env.") ||
                           (col && !g_str_has_prefix(col, "/.colosseum/tmp/"));
            if (blocked) {
                g_free(png);
                return g_strdup("browser shot: save= denied by workspace policy");
            }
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
        g_file_set_contents(out_path, (const char *)png, (gssize)png_len, NULL);
        char ierr[256] = {0};
        bool attached =
            tool_context_attach_image_bytes(tc, png, png_len, "image/png", detail, ierr, sizeof ierr);
        g_free(png);
        if (!attached) {
            return g_strdup_printf("browser shot: saved %s (%zu bytes), vision attach failed: %s",
                                   out_path, (size_t)png_len, ierr);
        }
        *kind = "out";
        return g_strdup_printf(
            "browser shot: attached %s (%zu bytes, %dx%d%s) to vision", out_path, (size_t)png_len,
            bs->width, bs->height, full ? " full" : (bs->mobile ? " mobile" : ""));
    }

    if (g_ascii_strcasecmp(sub, "click") == 0) {
        if (toks->len < 2) {
            return g_strdup("browser click: usage: &browser click <ref|css>");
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
            return g_strdup_printf("browser click: element not found: %s",
                                   (const char *)toks->pdata[1]);
        }
        g_autoptr(JsonParser) p = json_parser_new();
        if (!json_parser_load_from_data(p, pt_js, -1, NULL)) {
            return g_strdup("browser click: failed to compute element bounds");
        }
        JsonObject *po = json_node_get_object(json_parser_get_root(p));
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
        br_pump_events(bs, tc, 250, false);
        *kind = "out";
        g_autofree char *snap = br_take_snapshot(bs, tc, 60);
        g_autofree char *esc = tools_escape_sigils(snap);
        return g_strdup_printf("browser click %s (%.0f, %.0f)\n%s", (const char *)toks->pdata[1], x,
                               y, esc);
    }

    if (g_ascii_strcasecmp(sub, "type") == 0) {
        if (toks->len < 2) {
            return g_strdup("browser type: usage: &browser type <ref|css> [clear] [enter] (body: text)");
        }
        bool do_clear = false, do_enter = false;
        for (guint i = 2; i < toks->len; i++) {
            if (g_str_equal(toks->pdata[i], "clear")) {
                do_clear = true;
            } else if (g_str_equal(toks->pdata[i], "enter")) {
                do_enter = true;
            }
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
        const char *txt = body ? body : "";
        if (*txt) {
            g_autofree char *qtxt = br_json_escape_str(txt);
            g_autofree char *ip = g_strdup_printf("{\"text\":%s}", qtxt);
            if (!br_cdp_call(bs, tc, "Input.insertText", ip, 10000, NULL, &err)) {
                return g_strdup_printf("browser type: %s", err ? err : "insertText failed");
            }
        }
        if (do_enter) {
            br_dispatch_key(bs, tc, "Enter", NULL);
            br_pump_events(bs, tc, 200, false);
        }
        *kind = "out";
        return g_strdup_printf("browser type %s (%zu chars%s%s)", (const char *)toks->pdata[1],
                               strlen(txt), do_clear ? ", cleared" : "", do_enter ? ", enter" : "");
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
        br_pump_events(bs, tc, 120, false);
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
        br_pump_events(bs, tc, 150, false);
        *kind = "out";
        return g_strdup_printf("browser resize: %dx%d%s", bs->width, bs->height,
                               bs->mobile ? " (mobile)" : "");
    }

    if (g_ascii_strcasecmp(sub, "eval") == 0) {
        if (!body || !*body) {
            return g_strdup("browser eval: empty JavaScript body");
        }
        g_autofree char *val = NULL;
        if (!br_eval_js(bs, tc, body, 15000, &val, &err)) {
            return g_strdup_printf("browser eval error: %s", err ? err : "failed");
        }
        *kind = "out";
        g_autofree char *esc = tools_escape_sigils(val ? val : "undefined");
        return g_strdup_printf("browser eval\n%s", esc);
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
        "browser: unknown subcommand '%s' (use open, shot, snapshot, click, type, key, scroll, "
        "resize, eval, console, status, close)",
        sub);
}
