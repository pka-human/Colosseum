#pragma once
#include "agent.h"
#include "config.h"
#include "profile.h"
#include <glib.h>
#include <stdbool.h>

typedef struct {
    const char *host;        // default "127.0.0.1"
    int port;                // default 4096 (0 = ephemeral OS port)
    bool api_only;           // true = headless backend API only (no Web UI)
    bool open_browser;       // true = auto-open default browser on startup
    const char *auth_token;  // optional Bearer / X-API-Key token (NULL = unauthenticated localhost)
    const char *cors_origin; // optional CORS origin (default "*" if set or localhost)
    const char *web_dir;     // optional disk dir override for hot-reloading web UI
    int wake_interval_sec;       // optional periodic autonomous wakeup interval (0 = agent default/off)
    const char *wake_prompt;     // optional periodic wakeup prompt
    bool enable_scheduler;       // true = run autonomous timers + Lua watchers + periodic wakeups
    bool no_workspace;           // true = disable workspace FS endpoints & workspace env
#ifndef COLOSSEUM_SERVER_ONLY
    bool no_web_mods;            // true = disable Web UI mods loading & /mods/* serving
#endif
    int max_concurrent_sessions; // multi-session pool cap (0 = default 64)
} ColoServerConfig;

typedef struct ColoServer ColoServer;

// Create a Colosseum HTTP/SSE backend + web server wrapping an open Session/Config/Profile.
// Ownership of session/cfg/prof stays with caller (must outlive server).
ColoServer *colo_server_new(Session *session, ColoConfig *cfg, ProtocolProfile *prof,
                            const ColoServerConfig *opts, char *err, size_t err_size);

// Return the bound TCP port (useful when opts->port == 0).
int colo_server_port(const ColoServer *srv);

// Start serving in a background thread (non-blocking).
bool colo_server_start_async(ColoServer *srv);

// Run the accept loop in the current thread until stopped (e.g. SIGINT or colo_server_stop).
int colo_server_run(ColoServer *srv);

// Cooperatively stop the server and wake all SSE / pending tool-call waiters.
void colo_server_stop(ColoServer *srv);

// Inject an external/stdin/daemon event into the running server (wakes agent if idle or steers if busy).
bool colo_server_trigger_event(ColoServer *srv, const char *source, const char *message,
                               bool *queued_out);

void colo_server_free(ColoServer *srv);

#ifndef COLOSSEUM_SERVER_ONLY
// Utility: open URL in OS default browser (best-effort).
void colo_open_browser(const char *url);

// Probe an already-running Colosseum server on host:port via GET /api/health.
// Returns true and fills version/url_out when a live Colosseum instance answers.
bool colo_server_probe_http(const char *host, int port, char **version_out, char **url_out);
#endif
